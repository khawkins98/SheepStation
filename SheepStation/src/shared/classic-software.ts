/**
 * Grouping, selection defaults, and presentation helpers for the "Get Classic Software…" dialog.
 *
 * Pure and DOM-free so grouping rules (especially keeping add-ons opt-in and link-outs strictly
 * outside the staging selection) are directly unit-tested without spinning up a webview.
 */
import type { ClassicSoftwareEntry, ClassicSoftwareKind } from "./ipc-types.ts";

export interface ClassicSoftwareGroups {
  apps: ClassicSoftwareEntry[];
  addons: ClassicSoftwareEntry[];
  linkOuts: ClassicSoftwareEntry[];
}

export const CLASSIC_SOFTWARE_VOLUME_NAME = "Classic Software";

export const CLASSIC_SOFTWARE_MODAL_NOTE =
  "Downloads are verified and prepared on your host Mac (works even with SheepSSL off). " +
  "Insert the disc, then open Get Classic Software inside Mac OS 9.";

export const CLASSIC_SOFTWARE_ADDONS_NOTE =
  "Optional extensions and control panels. Installing system add-ons may require restarting Mac OS 9.";

export const CLASSIC_SOFTWARE_INSERTED_TOAST =
  "Classic Software disc inserted — double-click Get Classic Software on the Mac OS 9 desktop.";

/**
 * Partition manifest entries into the dialog's three sections.
 * Link-outs (and any entry marked non-selectable) stay out of checkbox groups so they can
 * never be passed to `stage_classic_software`.
 */
export function groupClassicSoftwareEntries(
  entries: readonly ClassicSoftwareEntry[],
): ClassicSoftwareGroups {
  const apps: ClassicSoftwareEntry[] = [];
  const addons: ClassicSoftwareEntry[] = [];
  const linkOuts: ClassicSoftwareEntry[] = [];
  for (const entry of entries) {
    if (!entry.selectable || entry.kind === "link-out") {
      linkOuts.push(entry);
    } else if (entry.kind === "extension" || entry.kind === "control-panel") {
      addons.push(entry);
    } else {
      apps.push(entry);
    }
  }
  return { apps, addons, linkOuts };
}

/**
 * Initial checkbox selection: only Classic Applications with `default_selected === true`.
 * System add-ons (extensions and control panels) are always opt-in so a user never installs
 * startup extensions they did not consciously pick.
 */
export function defaultClassicSoftwareSelection(
  entries: readonly ClassicSoftwareEntry[],
): Set<string> {
  const { apps } = groupClassicSoftwareEntries(entries);
  return new Set(apps.filter((entry) => entry.default_selected).map((entry) => entry.id));
}

export function formatClassicSoftwareSize(sizeBytes: number | null): string | null {
  if (sizeBytes === null || !Number.isFinite(sizeBytes) || sizeBytes <= 0) return null;
  if (sizeBytes >= 1024 * 1024 * 1024) {
    return `${(sizeBytes / (1024 * 1024 * 1024)).toFixed(2)} GB`;
  }
  if (sizeBytes >= 1024 * 1024) {
    return `${(sizeBytes / (1024 * 1024)).toFixed(1)} MB`;
  }
  return `${Math.max(1, Math.round(sizeBytes / 1024))} KB`;
}

export function classicSoftwareKindBadge(kind: ClassicSoftwareKind): string | null {
  switch (kind) {
    case "control-panel":
      return "Control Panel";
    case "extension":
      return "Extension";
    default:
      return null;
  }
}

export function classicSoftwareLinkOutBadge(entry: ClassicSoftwareEntry): string {
  switch (entry.source) {
    case "macintosh-garden":
      return "Hosted by Macintosh Garden";
    case "internet-archive":
      return "Hosted on Internet Archive";
    default:
      return entry.credit ? `Hosted by ${entry.credit}` : "Download manually";
  }
}

/**
 * Compact badge list shown beside a selectable item's title (add-on kind, license, download size).
 */
export function classicSoftwareItemBadges(entry: ClassicSoftwareEntry): string[] {
  const badges: string[] = [];
  const kindBadge = classicSoftwareKindBadge(entry.kind);
  if (kindBadge) badges.push(kindBadge);
  if (entry.license.trim()) badges.push(entry.license.trim());
  const size = formatClassicSoftwareSize(entry.size_bytes);
  if (size) badges.push(size);
  return badges;
}

/**
 * Collect only selectable IDs currently checked, in manifest order, so link-out IDs can never
 * slip into a `stage_classic_software` request.
 */
export function selectedClassicSoftwareIds(
  entries: readonly ClassicSoftwareEntry[],
  selectedIds: ReadonlySet<string>,
): string[] {
  const { apps, addons } = groupClassicSoftwareEntries(entries);
  return [...apps, ...addons]
    .filter((entry) => selectedIds.has(entry.id))
    .map((entry) => entry.id);
}

export function classicSoftwareSelectionSummary(
  entries: readonly ClassicSoftwareEntry[],
  selectedIds: ReadonlySet<string>,
): string {
  const { apps, addons } = groupClassicSoftwareEntries(entries);
  const chosen = [...apps, ...addons].filter((entry) => selectedIds.has(entry.id));
  if (chosen.length === 0) return "No items selected";
  const countLabel = chosen.length === 1 ? "1 item selected" : `${chosen.length} items selected`;
  const totalBytes = chosen.reduce((sum, entry) => sum + (entry.size_bytes && entry.size_bytes > 0 ? entry.size_bytes : 0), 0);
  const totalSize = formatClassicSoftwareSize(totalBytes);
  return totalSize ? `${countLabel} · ${totalSize}` : countLabel;
}

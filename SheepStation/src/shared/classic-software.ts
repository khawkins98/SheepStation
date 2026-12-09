/**
 * Grouping, selection defaults, tab metadata, and presentation helpers for the unified
 * Software Library modal (`#catalog-modal`).
 *
 * Pure and DOM-free so grouping rules (especially keeping add-ons opt-in and link-outs strictly
 * outside the staging selection) are directly unit-tested without spinning up a webview.
 */
import type { ClassicSoftwareEntry, ClassicSoftwareKind } from "./ipc-types.ts";

export type SoftwareLibraryTab = "apps" | "themes" | "addons" | "games" | "links";

export interface SoftwareLibraryTabSpec {
  id: SoftwareLibraryTab;
  label: string;
  /** True when the tab participates in the shared Classic Software multi-select disc builder. */
  selectable: boolean;
}

export const SOFTWARE_LIBRARY_TABS: readonly SoftwareLibraryTabSpec[] = [
  { id: "apps", label: "Apps", selectable: true },
  { id: "themes", label: "Themes", selectable: true },
  { id: "addons", label: "Add-ons", selectable: true },
  { id: "games", label: "Games", selectable: false },
  { id: "links", label: "More", selectable: false },
];

export function isSelectableSoftwareTab(tab: SoftwareLibraryTab): boolean {
  return tab === "apps" || tab === "themes" || tab === "addons";
}

export function resolveInitialSoftwareLibraryTab(options?: {
  initialTab?: SoftwareLibraryTab;
  hasFailure?: boolean;
}): SoftwareLibraryTab {
  if (options?.initialTab) return options.initialTab;
  return options?.hasFailure ? "games" : "apps";
}

export interface ClassicSoftwareGroups {
  apps: ClassicSoftwareEntry[];
  themes: ClassicSoftwareEntry[];
  addons: ClassicSoftwareEntry[];
  linkOuts: ClassicSoftwareEntry[];
}

export const CLASSIC_SOFTWARE_VOLUME_NAME = "Classic Software";

export const CLASSIC_SOFTWARE_MODAL_NOTE =
  "Downloads are verified and prepared on your host Mac (works even with SheepSSL off). " +
  "Insert the disc, then open Get Classic Software inside Mac OS 9.";

export const CLASSIC_SOFTWARE_THEMES_NOTE =
  "Installs natively into Mac OS 9’s Appearance Control Panel — no restart required.";

export const CLASSIC_SOFTWARE_ADDONS_NOTE =
  "Control Panels and Extensions modify your System Folder and are opt-in (unchecked by default). " +
  "Installing system add-ons may require restarting Mac OS 9.";

export const CLASSIC_SOFTWARE_LINKS_NOTE =
  "Hosted by Macintosh Garden. Open a page in your browser to download manually, then drag the " +
  "downloaded file onto your Mac window or use Insert Disc.";

export const CLASSIC_SOFTWARE_INSERTED_TOAST =
  "Classic Software disc inserted — open it on the Mac OS 9 desktop and double-click Get Classic Software.";

export const CLASSIC_SOFTWARE_MOUNTED_TOAST =
  "Classic Software mounted on your Mac's desktop — return to Get Classic Software (or open the Classic Software disk) to install.";

/**
 * Partition manifest entries into the dialog's four sections.
 * Link-outs (and any entry marked non-selectable) stay out of checkbox groups so they can
 * never be passed to `stage_classic_software`.
 */
export function groupClassicSoftwareEntries(
  entries: readonly ClassicSoftwareEntry[],
): ClassicSoftwareGroups {
  const apps: ClassicSoftwareEntry[] = [];
  const themes: ClassicSoftwareEntry[] = [];
  const addons: ClassicSoftwareEntry[] = [];
  const linkOuts: ClassicSoftwareEntry[] = [];
  for (const entry of entries) {
    if (!entry.selectable || entry.kind === "link-out") {
      linkOuts.push(entry);
    } else if (entry.kind === "theme") {
      themes.push(entry);
    } else if (entry.kind === "extension" || entry.kind === "control-panel") {
      addons.push(entry);
    } else {
      apps.push(entry);
    }
  }
  return { apps, themes, addons, linkOuts };
}

/**
 * Initial checkbox selection: Classic Applications and Appearance Themes that are selectable
 * and marked `default_selected === true`. System add-ons (extensions and control panels) stay
 * opt-in so a user never installs startup extensions they did not consciously pick.
 */
export function defaultClassicSoftwareSelection(
  entries: readonly ClassicSoftwareEntry[],
): Set<string> {
  const { apps, themes } = groupClassicSoftwareEntries(entries);
  return new Set(
    [...apps, ...themes]
      .filter((entry) => entry.selectable && entry.default_selected)
      .map((entry) => entry.id),
  );
}

/**
 * Resolve the modal's initial Classic Software selection. When reopening after a failed
 * preparation (`initialSelection` provided), keep only the selectable IDs the user chose
 * (so link-out or stale IDs can never slip in); otherwise start from the recommended defaults.
 */
export function resolveInitialClassicSoftwareSelection(
  entries: readonly ClassicSoftwareEntry[],
  initialSelection?: readonly string[],
): Set<string> {
  if (!initialSelection) return defaultClassicSoftwareSelection(entries);
  const preserved = selectedClassicSoftwareIds(entries, new Set(initialSelection));
  return preserved.length > 0
    ? new Set(preserved)
    : defaultClassicSoftwareSelection(entries);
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
    case "theme":
      return "Appearance theme";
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
 * Compact badge list shown beside a selectable item's title (item kind, license, download size).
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
  const { apps, themes, addons } = groupClassicSoftwareEntries(entries);
  return [...apps, ...themes, ...addons]
    .filter((entry) => selectedIds.has(entry.id))
    .map((entry) => entry.id);
}

/**
 * Cross-tab footer summary for the unified Software Library modal. Names which selectable
 * categories have checked items whenever the selection spans more than one tab, so switching
 * tabs never hides that items remain selected elsewhere.
 */
export function classicSoftwareTabSelectionSummary(
  entries: readonly ClassicSoftwareEntry[],
  selectedIds: ReadonlySet<string>,
): string {
  const { apps, themes, addons } = groupClassicSoftwareEntries(entries);
  const chosenApps = apps.filter((entry) => selectedIds.has(entry.id));
  const chosenThemes = themes.filter((entry) => selectedIds.has(entry.id));
  const chosenAddons = addons.filter((entry) => selectedIds.has(entry.id));
  const chosen = [...chosenApps, ...chosenThemes, ...chosenAddons];
  if (chosen.length === 0) return "No items selected";

  const categories: string[] = [];
  if (chosenApps.length > 0) categories.push("Apps");
  if (chosenThemes.length > 0) categories.push("Themes");
  if (chosenAddons.length > 0) categories.push("Add-ons");

  let countLabel = `${chosen.length} selected`;
  if (categories.length === 2) {
    countLabel = `${chosen.length} selected (${categories[0]}, ${categories[1]})`;
  } else if (categories.length === 3) {
    countLabel = `${chosen.length} selected (${categories[0]}, ${categories[1]}, ${categories[2]})`;
  }

  const totalBytes = chosen.reduce(
    (sum, entry) => sum + (entry.size_bytes && entry.size_bytes > 0 ? entry.size_bytes : 0),
    0,
  );
  const totalSize = formatClassicSoftwareSize(totalBytes);
  return totalSize ? `${countLabel} · ${totalSize}` : countLabel;
}

export function classicSoftwarePrepareButtonLabel(
  selectedCount: number,
  mode: "disc" | "mount" = "disc",
): string {
  const base = mode === "mount" ? "Prepare & Mount" : "Prepare & Insert Disc";
  return selectedCount > 0 ? `${base} (${selectedCount})` : base;
}

export function classicSoftwareSelectionMatchesDefaults(
  entries: readonly ClassicSoftwareEntry[],
  selectedIds: ReadonlySet<string>,
): boolean {
  const defaults = defaultClassicSoftwareSelection(entries);
  const chosen = selectedClassicSoftwareIds(entries, selectedIds);
  if (chosen.length !== defaults.size) return false;
  return chosen.every((id) => defaults.has(id));
}

const OPTICAL_OCCUPIED_PATTERNS: readonly RegExp[] = [
  /eject the current disc(?:\s+inside mac os)?\s+before inserting another disc/i,
  /eject the current disc first/i,
  /\btray\s+(?:is\s+)?full\b/i,
];

function errorMessageText(err: unknown): string {
  if (typeof err === "string") return err;
  if (err instanceof Error) return err.message;
  if (
    err !== null &&
    typeof err === "object" &&
    "message" in err &&
    typeof (err as { message: unknown }).message === "string"
  ) {
    return (err as { message: string }).message;
  }
  return err == null ? "" : String(err);
}

/**
 * Detect when `insert_runtime_optical` refused because another disc is still mounted in the
 * Mac's single optical drive. Deliberately excludes removable/exchange-disk refusals, which
 * require stopping the Mac rather than ejecting a disc in Mac OS.
 */
export function isOpticalDriveOccupiedError(err: unknown): boolean {
  const message = errorMessageText(err);
  if (!message) return false;
  return OPTICAL_OCCUPIED_PATTERNS.some((pattern) => pattern.test(message));
}

/**
 * Calm inline notice shown inside `#catalog-modal` when a disc is already in the drive,
 * reassuring the user that preparing/caching still runs right away and SheepStation will guide
 * the disc swap once the image is ready.
 */
export function classicSoftwareOccupiedNotice(discName: string | null): string {
  const trimmed = discName?.trim() ?? "";
  const subject = trimmed || "A disc";
  return `${subject} is in the drive — SheepStation will build the disc now and guide the swap.`;
}

export interface FailedClassicSoftwareItem {
  entry: ClassicSoftwareEntry;
  reason: string;
}

const CLASSIC_SOFTWARE_CLI_PREFIX =
  /^(?:sheep\s+)?classic-software\s+[^\s:]+\s*:\s*/i;

/**
 * Identify which package in `attemptedIds` caused `stage_classic_software` to fail, when the
 * CLI emitted a per-package error (`"<Title>: <reason>"`). Returns `null` for global errors
 * (missing tools, host disk full, etc.) or titles not in `attemptedIds`.
 */
export function identifyFailedClassicSoftwareItem(
  rawError: unknown,
  entries: readonly ClassicSoftwareEntry[],
  attemptedIds: readonly string[],
): FailedClassicSoftwareItem | null {
  const cleaned = errorMessageText(rawError)
    .replace(CLASSIC_SOFTWARE_CLI_PREFIX, "")
    .trim();
  if (!cleaned) return null;
  const attemptedSet = new Set(attemptedIds);
  // Match longest title first so a prefix title never shadows a longer one.
  const candidates = entries
    .filter((entry) => attemptedSet.has(entry.id))
    .sort((a, b) => b.title.length - a.title.length);
  for (const entry of candidates) {
    const prefix = `${entry.title}:`;
    if (cleaned.startsWith(prefix)) {
      const reason = cleaned.slice(prefix.length).trim();
      return { entry, reason: reason || cleaned };
    }
  }
  return null;
}

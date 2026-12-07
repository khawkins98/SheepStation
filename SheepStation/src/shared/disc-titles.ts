/**
 * Human-readable names for staged discs, keyed by the staged cache path.
 *
 * `stage_software` names the cache file after a content hash
 * (`~/Library/Application Support/SheepStation/staged/<64-hex>.img`). `stage_software` now takes
 * an optional `volumeName`, forwarded to `sheep stage --volume-name`, so the disc that lands on
 * the guest's desktop can be stamped with the title the user actually picked instead of always
 * falling back to the download's filename -- this module is the one place that decides what
 * volume name a title resolves to (`volumeNameFor`), so the name sent to the backend and the name
 * remembered/displayed here can never drift apart. Whenever this app stages a disc, it already
 * knows the title the user picked (the catalogue entry's title, or the dropped/picked file's own
 * name via `titleFromFileName`) at the moment it calls `stage_software` -- remember it here, keyed
 * by the cache path the backend returns, and prefer it over the hash everywhere the app displays a
 * disc.
 *
 * Since the cache path is content-addressed, the same title survives a re-insert of the same
 * file even after an app restart, as long as this record (persisted by the caller, typically to
 * `localStorage`) was kept.
 */

export type DiscTitleRecord = Record<string, string>;

/**
 * HFS volume names are capped at 27 characters and cannot contain a colon (classic Mac OS
 * reserves it as the path separator) -- `sheep stage --volume-name` enforces both and fails
 * loudly on a bad name rather than silently truncating.
 */
export const MAX_VOLUME_NAME_LENGTH = 27;

/**
 * The volume name to request for `title`, and the name to remember/display alongside it.
 *
 * Callers MUST use this same value for both the `--volume-name` sent to `stage_software` and the
 * title saved via `rememberDiscTitle` -- computing the two independently is exactly how the app
 * ends up showing one name while the guest's desktop shows another. Truncation trades fidelity to
 * the full title for agreement between the two surfaces, which matters more (a shortened name the
 * user sees everywhere beats a full name in the UI that disagrees with the disc icon).
 *
 * This does not attempt to predict whether `title` is representable in MacRoman (the on-disk HFS
 * encoding) -- some titles legitimately cannot be (e.g. CJK, emoji), and `sheep stage` already
 * fails with a clear, catchable error for those; duplicating that check here would only risk the
 * two disagreeing about what counts as valid.
 */
export function volumeNameFor(title: string): string {
  return title.replace(/:/g, "-").slice(0, MAX_VOLUME_NAME_LENGTH);
}

/**
 * The display title for a locally picked or dropped file: its name without the extension, never
 * the content-hash `stage_software` eventually caches it under. Pass the result to
 * `volumeNameFor` before sending it on as `--volume-name`, and use the same result to remember/
 * display the disc's title, so the picker and drag-drop paths agree with the catalogue path about
 * where a disc's name comes from.
 */
export function titleFromFileName(fileName: string): string {
  const dot = fileName.lastIndexOf(".");
  return dot > 0 ? fileName.slice(0, dot) : fileName;
}

/** Return `titles` with `path` remembered as `title`, without mutating the input. */
export function rememberDiscTitle(
  titles: DiscTitleRecord,
  path: string,
  title: string,
): DiscTitleRecord {
  if (!path || !title) return titles;
  return { ...titles, [path]: title };
}

/**
 * The human title for `path`, or `fallback` when nothing was ever remembered for it (e.g. a disc
 * staged by an older version of the app, or before this record existed).
 */
export function discTitleFor(
  titles: DiscTitleRecord,
  path: string,
  fallback: string,
): string {
  return titles[path] || fallback;
}

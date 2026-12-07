/**
 * Product filename rename offers. Native HFS+ copies preserve valid long names;
 * reserved-character changes must be shown before the host folder is renamed.
 * The shared product planner in volumes.rs owns preview, apply and locked recheck.
 * This module owns the wording, not the legacy 31-character display-name policy.
 */

/** One name the Mac will not take, as `volumes.rs` reports it. */
export interface NameChange {
  /** Folder holding it, relative to the disk's root, '/' separated. Empty at the top. */
  folder: string;
  from: string;
  to: string;
}

/** How many renames to spell out before falling back to a count. */
export const RENAME_LIST_LIMIT = 8;

/** Where the file is now, said the way a person would look for it. */
export function changedNamePath(change: NameChange): string {
  return change.folder ? `${change.folder}/${change.from}` : change.from;
}

/**
 * The `old -> new` lines to show, capped so a hundred-file drop is still a readable dialog
 * rather than a wall that pushes the buttons off the bottom of the screen.
 */
export function renameOfferLines(changes: NameChange[], limit = RENAME_LIST_LIMIT): string[] {
  const shown = changes.slice(0, limit).map((change) => `${changedNamePath(change)} → ${change.to}`);
  const rest = changes.length - shown.length;
  if (rest > 0) shown.push(`and ${rest} more`);
  return shown;
}

/** The sentence above the list: what is wrong, in the plural the situation actually has. */
export function renameOfferSummary(changes: NameChange[]): string {
  return changes.length === 1
    ? "One name uses a character Mac OS keeps for itself:"
    : `${changes.length} names use a character Mac OS keeps for itself:`;
}

/**
 * What was renamed, reported AFTER it worked -- so the file can be found under its new
 * name instead of being quietly not-where-it-was.
 */
export function renameReport(changes: NameChange[]): string {
  if (changes.length === 0) return "";
  if (changes.length === 1) {
    return `Renamed to fit the Mac: “${changedNamePath(changes[0])}” is now “${changes[0].to}”.`;
  }
  const first = changes.slice(0, 3).map((change) => `“${change.to}”`).join(", ");
  const rest = changes.length - Math.min(3, changes.length);
  return rest > 0
    ? `${changes.length} items were renamed to fit the Mac, including ${first}.`
    : `${changes.length} items were renamed to fit the Mac: ${first}.`;
}

/**
 * The same report for the Software Library, which SHORTENS rather than offering.
 *
 * A title from the Library is not the user's own files: they did not choose the names
 * inside a downloaded archive and cannot reach into it to change them, so "Shorten these
 * names?" would be a question with only one possible answer standing between them and the
 * software. `sheep stage` shortens, and this is how they are told.
 *
 * THE CAVEAT IS NOT BURIED. Classic Mac software finds its files BY NAME -- a renamed file
 * inside an application folder can leave a title that launches and then fails. That is
 * accepted (the alternative is a title that cannot be added at all, and archives of the era
 * mostly hold short names -- the offenders are usually modern re-packagings where the long
 * name is a readme), but it is said plainly here so a later failure is attributable rather
 * than mysterious.
 */
export function stagedRenameReport(changes: NameChange[]): string {
  if (changes.length === 0) return "";
  return `${renameReport(changes)} Classic software looks for its files by name, so this can change how the software runs.`;
}

export type RenamePlan =
  | { action: "rename"; report: string }
  | { action: "tell"; message: string };

/**
 * What the offer's two endings mean.
 *
 * Cancel says what did NOT happen, rather than closing on silence: a dismissal that looks
 * from the outside like an action that quietly failed is the exact bug this app's dialog
 * seam was built to remove (design spec 4.4). Nothing has been renamed at the point this
 * runs, so cancelling leaves every file under the name the user gave it.
 */
export function renameOfferPlan(
  confirmed: boolean,
  changes: NameChange[],
  cancelledMessage: string,
): RenamePlan {
  if (!confirmed) return { action: "tell", message: cancelledMessage };
  return { action: "rename", report: renameReport(changes) };
}

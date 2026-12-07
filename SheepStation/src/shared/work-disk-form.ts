/**
 * The Create Work Disk dialog's rules, kept out of the DOM so they can be tested.
 *
 * This exists because the flow it replaces did not work at all. It asked for the name and the
 * size with two `window.prompt()` calls, and `window.prompt()` cannot work here: wry installs a
 * `WKUIDelegate` that implements only the file-open panel and the media-capture and new-window
 * callbacks, and WebKit's contract is that an unimplemented JS-panel method means the panel is
 * never shown and the call returns its "dismissed" value immediately -- `null` for `prompt`.
 * Measured directly against a `WKWebView` carrying a delegate of that same shape: `prompt`
 * returned `null` and `confirm` returned `false`, with no dialog drawn. So the very first line of
 * the handler took the cancel branch and the button did nothing, every time, for everyone.
 *
 * Two consequences shape this file:
 *
 * 1. **Validation happens while the dialog is still up.** The prompt flow could only check a
 *    value after the box had gone, so the only way to report a bad size was a toast telling you
 *    to start over. Limits belong on screen next to the field, and a rejected value has to leave
 *    what you typed where you can fix it.
 * 2. **Cancelling is an outcome, not an absence.** `workDiskPlan` maps *both* endings to
 *    something the app then says or does, so "I dismissed it" and "it silently failed" can never
 *    look the same from the outside (design spec section 4.4).
 *
 * The size bounds are not invented here: they come from the backend's own
 * `workDiskMinMb`/`workDiskMaxMb`/`workDiskDefaultMb`, so the dialog cannot offer a size
 * `create_work_disk` would then refuse. The fallbacks below apply only when the emulator has not
 * answered yet, and match the backend's defaults.
 */

import { formatMb } from "./format.ts";

/** The size range the backend will accept, resolved for display and for validation. */
export interface WorkDiskLimits {
  minMb: number;
  maxMb: number;
  defaultMb: number;
}

/** Just enough of `WritableVolumesStatus` to resolve limits, so tests need no VM. */
export interface WorkDiskLimitSource {
  workDiskMinMb?: number;
  workDiskMaxMb?: number;
  workDiskDefaultMb?: number;
}

export const WORK_DISK_NAME_MAX = 27;

const FALLBACK_LIMITS: WorkDiskLimits = { minMb: 32, maxMb: 8000, defaultMb: 250 };

/**
 * The bounds to show and enforce. `null` is "the emulator has not been asked yet", not "no
 * limits": falling back to the backend's own defaults keeps the dialog usable in that window
 * rather than letting it offer an unbounded size the create would reject.
 */
export function workDiskLimits(source: WorkDiskLimitSource | null | undefined): WorkDiskLimits {
  return {
    minMb: source?.workDiskMinMb ?? FALLBACK_LIMITS.minMb,
    maxMb: source?.workDiskMaxMb ?? FALLBACK_LIMITS.maxMb,
    defaultMb: source?.workDiskDefaultMb ?? FALLBACK_LIMITS.defaultMb,
  };
}

/** What the user asked for, once both fields are known to be good. */
export interface WorkDiskRequest {
  name: string;
  sizeMb: number;
}

export type WorkDiskValidation =
  | { ok: true; request: WorkDiskRequest }
  /** `field` is which input to put the caret back in; the dialog stays up either way. */
  | { ok: false; field: "name" | "size"; message: string };

/**
 * Check both fields together and report the first problem.
 *
 * Name first, because it is the field focus lands in and reporting the second field's problem
 * while the first is also wrong would make the dialog feel like it is moving the goalposts.
 *
 * The 27-character ceiling is HFS's, not ours: a longer name is not truncated, it is refused, so
 * it has to be caught before the create runs.
 */
export function validateWorkDiskForm(
  rawName: string,
  rawSize: string,
  limits: WorkDiskLimits,
): WorkDiskValidation {
  const name = rawName.trim();
  if (name.length === 0) {
    return { ok: false, field: "name", message: "Give the disk a name so you can tell it apart on the Mac's desktop." };
  }
  if (name.length > WORK_DISK_NAME_MAX) {
    return {
      ok: false,
      field: "name",
      message: `That name is ${name.length} characters. Mac OS allows up to ${WORK_DISK_NAME_MAX}.`,
    };
  }

  const size = rawSize.trim();
  // Deliberately not parseInt: it reads "250abc" as 250 and "2.5" as 2, so a typo would be
  // silently reinterpreted as a size the user did not ask for and then acted on.
  if (!/^\d+$/.test(size)) {
    return {
      ok: false,
      field: "size",
      message: `Enter the size in whole megabytes, for example ${limits.defaultMb}.`,
    };
  }
  const sizeMb = Number.parseInt(size, 10);
  if (sizeMb < limits.minMb || sizeMb > limits.maxMb) {
    return {
      ok: false,
      field: "size",
      message: `Choose a size between ${formatMb(limits.minMb)} MB and ${formatMb(limits.maxMb)} MB.`,
    };
  }

  return { ok: true, request: { name, sizeMb } };
}

/**
 * What the app does with however the dialog ended.
 *
 * `null` is the dismissal -- Escape, Cancel, the close button, or a click outside the panel. It
 * gets a `"tell"` plan rather than nothing at all, which is the whole point: the bug being fixed
 * here was an action that produced no dialog, no message, and no disk, so the app must never
 * again let "you chose not to" and "it quietly went wrong" present identically. `"tell"` also
 * carries no busy scope, which is what keeps a cancel from leaving the storage overlay up.
 */
export type WorkDiskPlan =
  | { action: "create"; request: WorkDiskRequest; busyLabel: string }
  | { action: "tell"; message: string };

export function workDiskPlan(outcome: WorkDiskRequest | null): WorkDiskPlan {
  if (outcome === null) return { action: "tell", message: "No Work Disk was created." };
  return {
    action: "create",
    request: outcome,
    busyLabel: `Creating "${outcome.name}"…`,
  };
}

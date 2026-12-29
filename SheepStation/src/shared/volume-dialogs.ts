/**
 * What the two writable-volume dialogs mean, kept out of the DOM so it can be tested.
 *
 * Same shape and same reason as `workDiskPlan` in work-disk-form.ts: every ending of a dialog
 * maps to something the app then does or says, so "I chose not to" can never look, from the
 * outside, like "it quietly failed" (design spec 4.4). Both dialogs below replace a
 * `window.confirm()` that could not work in this webview -- measured returning `false`
 * unconditionally with nothing drawn -- so both were shipped broken, in different ways.
 */

/** Hand-over: take the disk off the Mac and open its contents in a folder on this computer. */
export type HandOverPlan =
  | { action: "hand-over" }
  | { action: "tell"; message: string };

/**
 * `confirm()` returning false meant this always took the `break`, so "Open on This Computer…" was a
 * button that did nothing at all -- the same silent no-op as the Work Disk button, in the other
 * host-access mode.
 */
export function handOverPlan(confirmed: boolean): HandOverPlan {
  if (!confirmed) return { action: "tell", message: "The disk is still on the Mac." };
  return { action: "hand-over" };
}

/**
 * Forget: what to do with a disk being taken off this Mac.
 *
 * Three outcomes, which is the whole problem with what this replaces. The old code was
 * `const deleteImage = confirm(...)` with no `break` on cancel, so:
 *
 * - there was no way to back out -- the disk was disconnected whatever you clicked, because
 *   "cancel" was spent on choosing *not to delete* rather than on *not doing this*; and
 * - since `confirm()` is always false here, `deleteImage` was always false, so the delete this
 *   dialog exists to offer was unreachable.
 *
 * The first of those is the more serious: a silently forced action is worse than a silent no-op,
 * because the user cannot even tell they were not asked. Three outcomes need three buttons.
 */
export type ForgetVolumeChoice = "cancel" | "keep" | "delete";

export type ForgetVolumePlan =
  | { action: "forget"; deleteImage: boolean; success: string }
  | { action: "tell"; message: string };

export function forgetVolumePlan(choice: ForgetVolumeChoice): ForgetVolumePlan {
  if (choice === "cancel") return { action: "tell", message: "The disk was left as it is." };
  return {
    action: "forget",
    deleteImage: choice === "delete",
    success: choice === "delete"
      ? "The disk has been deleted."
      : "The disk has been disconnected. Its file is still on this computer.",
  };
}

/**
 * Persistence choice when attaching a 2nd+ active writable disk while the Mac is running.
 */
export type WritablePersistenceChoice = "cancel" | "session" | "remember";

export type WritablePersistencePlan =
  | { action: "attach"; sessionOnly: boolean }
  | { action: "tell"; message: string };

export function writablePersistencePlan(
  choice: WritablePersistenceChoice,
): WritablePersistencePlan {
  if (choice === "cancel") {
    return { action: "tell", message: "The disk was not attached." };
  }
  return {
    action: "attach",
    sessionOnly: choice === "session",
  };
}

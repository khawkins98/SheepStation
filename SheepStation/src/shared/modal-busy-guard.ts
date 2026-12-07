/**
 * Where a close request for a busy-eligible modal came from.
 *
 * - "user": the person clicked the close button, pressed Escape, clicked outside the panel, or
 *   tabbed to the close button and pressed Enter -- any gesture aimed at the modal itself. This
 *   is the ONLY origin the busy gate applies to.
 * - "programmatic": the app is closing the modal as a step of an operation it started, e.g.
 *   `resolveCatalogEntry` dismissing the catalogue picker once it knows which title to stage.
 *   This runs from *inside* the very `withStorageBusy` scope the gate exists to protect against
 *   being bypassed -- gating it identically to a user close would silently swallow it (the
 *   modal never actually closes, then reappears stale once the overlay clears; see the 2026-08
 *   regression this type was introduced to prevent), so it must always be allowed through.
 */
export type ModalCloseOrigin = "user" | "programmatic";

/**
 * Whether a modal's close affordances (Escape, the close button, clicking outside the panel)
 * should be honoured right now, given who/what is asking and a possibly-in-flight `storageBusy`
 * operation.
 *
 * Extracted so the decision is testable without a DOM. `showCatalogModal` can start a
 * `withStorageBusy` scope (a catalogue fetch, then a software-stage build) while it is still on
 * screen. The busy overlay's z-index sits above the modal, which blocks the mouse from reaching
 * the close button -- but that alone is not enough: the modal's Escape handler is a
 * `document`-level `keydown` listener that stays live for the modal's whole lifetime regardless
 * of `storageBusy`, and Tab can still reach the close button through the browser's native focus
 * order even when nothing draws attention to it. A *user-initiated* close that ran while busy
 * would remove the dialog, return focus to the opener, and leave the in-flight
 * fetch/stage/insert running unaffected -- the dialog looks gone, but nothing was actually
 * cancelled. The gate has to live at the point where closing actually happens, not only in how
 * focus or hit-testing is computed.
 *
 * Only `origin === "user"` is ever blocked. A `"programmatic"` close (the busy operation
 * dismissing the modal it owns, e.g. once a catalogue fetch resolves to a title worth staging)
 * must always proceed even while `storageBusy` is set for that very operation -- otherwise the
 * modal can never close itself and a later `show-catalog` action finds a stale one still in the
 * DOM (see `ModalCloseOrigin`'s doc comment).
 */
export function isModalCloseBlocked(
  origin: ModalCloseOrigin,
  busy: { vmId: string; label: string } | null,
): boolean {
  return origin === "user" && busy !== null;
}

/**
 * The single place a modal's actual dismissal (`dismiss`: `overlay.remove()`, detaching its
 * keydown listener, restoring focus -- whatever the caller's real side effects are) should run
 * through. Callers must not reimplement `isModalCloseBlocked`'s check inline next to their own
 * dismiss logic; that duplication is exactly how the "programmatic close swallowed by the same
 * gate as a user close" regression happened. Returns whether the close actually happened, so a
 * caller that cares (tests; a future caller that wants to know) does not have to infer it.
 */
export function attemptModalClose(
  origin: ModalCloseOrigin,
  busy: { vmId: string; label: string } | null,
  dismiss: () => void,
): boolean {
  if (isModalCloseBlocked(origin, busy)) return false;
  dismiss();
  return true;
}

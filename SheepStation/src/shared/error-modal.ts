/**
 * Where every error in this app is reported.
 *
 * WHY IT IS NOT A TOAST ANY MORE. Errors used to render as a small red toast: the whole
 * message in the danger colour on a pink tint, at 13px, with a faint ✕ in the corner. The
 * words from the person who hit it were "super hard to read and dismiss". Red-on-pink is a
 * contrast failure in both themes, and the app's errors are not one-liners -- they carry a
 * bug-report zip path, an exported filename, a hash prefix, a Terminal command to run. That
 * content is the reason error toasts never expired, and a strip in the corner of the window
 * was the wrong home for it.
 *
 * So errors get a dialog: normal body colour, room for four lines, selectable text, and a
 * real button rather than a glyph. Informational and success messages stay as toasts -- they
 * say nothing worth keeping and should keep fading.
 *
 * ONE SURFACE, NOT TWO. `showToast(message, "error")` routes here, so the ~75 call sites are
 * unchanged and there is no rule for anyone to remember about which errors are "big enough"
 * for a dialog. Two error surfaces with a vague boundary would be worse than one.
 *
 * WHAT HAPPENS WHEN AN ERROR ARRIVES WITH A DIALOG ALREADY OPEN. It queues. Errors usually
 * come from an action started in a dialog, so this is the common case rather than the exotic
 * one, and the other two options are both wrong: replacing destroys the dialog the user is
 * part-way through answering, and stacking breaks the shell's contract -- `openModal`'s
 * Escape handler lives on `document`, so one Escape would dismiss BOTH dialogs, and the one
 * underneath would resolve with its cancel value without ever being read. Queued means an
 * error is delayed, never dropped (design spec 4.4). A `MutationObserver` on `<body>` pumps
 * the queue the moment the screen is free, so nothing waits on a poll.
 */
import { escapeHtml } from "./escape.ts";
import { openModal } from "./modal-shell.ts";

/**
 * Add a message to the queue, collapsing one that is already waiting.
 *
 * De-duplication is not dropping information: a retry loop that fails five times has one
 * thing to say, and five identical dialogs to click through would be its own bug. Only exact
 * duplicates still in the queue collapse -- an error already shown and dismissed can be
 * reported again, because that is a second occurrence the user chose to move past.
 */
export function enqueueError(pending: readonly string[], message: string): string[] {
  if (pending.includes(message)) return [...pending];
  return [...pending, message];
}

/**
 * The error dialog's body: the message itself, then one standing next step.
 *
 * Many of the ~75 callers pass `Something failed: ${err}` with nothing after it, so the dialog
 * often ended on a backend sentence and an OK button, and a newcomer had no way forward. Rewriting
 * every caller is a larger job; this guarantees every error at least names where to go next. The
 * route it names is real: Help → Create Bug Report… is the `help.bugreport` item in the app menu
 * (src-tauri/src/main.rs). The message stays first and unchanged, because specs and users quote it.
 */
/**
 * The ids the dialog names as its description (#2573). The overlay is an alertdialog labelled
 * only by its title, so without these VoiceOver announced "Something Went Wrong" and the OK
 * button, and never what had gone wrong.
 */
export const ERROR_MESSAGE_ID = "error-modal-message";
export const ERROR_NEXT_STEP_ID = "error-modal-next";
export const ERROR_DESCRIBED_BY = `${ERROR_MESSAGE_ID} ${ERROR_NEXT_STEP_ID}`;

export function renderErrorBody(message: string): string {
  return `
      <p class="error-modal__message" id="${ERROR_MESSAGE_ID}">${escapeHtml(message)}</p>
      <p class="ss-text-muted error-modal__next" id="${ERROR_NEXT_STEP_ID}">If this keeps happening, choose Help → Create Bug Report… to collect the details for a report.</p>
      <div class="modal-panel__actions">
        <button class="btn btn-primary" data-modal="cancel">OK</button>
      </div>`;
}

let pending: string[] = [];
let showing = false;
let watching = false;
let idleWaiters: Array<() => void> = [];

/**
 * Resolves once every reported error has been shown and dismissed (at once if there is none).
 *
 * For a window that is about to destroy itself: the Setup Assistant reported "Mac created, but
 * start failed" and then closed, taking the dialog with it before it could be read. Await this
 * before tearing down a window that has just reported an error. Do not await it on a path the
 * user cannot see, since it waits for a person to press OK.
 */
export function errorsDismissed(): Promise<void> {
  if (!showing && pending.length === 0) return Promise.resolve();
  return new Promise<void>((resolve) => idleWaiters.push(resolve));
}

function releaseIdleWaiters(): void {
  if (showing || pending.length > 0) return;
  const waiters = idleWaiters;
  idleWaiters = [];
  for (const resolve of waiters) resolve();
}

/** Any dialog at all, including one of ours. */
function aModalIsOpen(): boolean {
  return document.querySelector(".modal-overlay") !== null;
}

/**
 * Report an error to the user. Called by `showToast(..., "error")`; call that, not this, so
 * every report goes through one place.
 */
export function reportError(message: string): void {
  pending = enqueueError(pending, message);
  watchForAFreeScreen();
  pump();
}

function watchForAFreeScreen(): void {
  if (watching || typeof MutationObserver === "undefined" || !document.body) return;
  watching = true;
  // Overlays are appended to and removed from <body> directly, so its child list is exactly
  // the signal "a dialog opened or closed". Never disconnected: the app can report an error
  // at any point in its life, and this fires only on that one narrow mutation.
  new MutationObserver(() => pump()).observe(document.body, { childList: true });
}

function pump(): void {
  if (showing || pending.length === 0) return;
  // Someone else's dialog owns the screen. The observer brings us back.
  if (aModalIsOpen()) return;
  const message = pending[0];
  pending = pending.slice(1);
  showing = true;
  void openModal<void>({
    id: "error-modal",
    title: "Something Went Wrong",
    panelClass: "modal-panel--error",
    // An error arrives unasked, which is what alertdialog means; and the message has to be read
    // with the title, not only the OK button that takes focus.
    role: "alertdialog",
    describedBy: ERROR_DESCRIBED_BY,
    cancelValue: undefined,
    // Never gated: an error report has nothing to protect, and a storage operation in
    // flight must not be able to trap its own failure on screen.
    busy: () => null,
    body: renderErrorBody(message),
    // `data-modal="cancel"` is already wired to the shell's dismissal path, so this only has
    // to say where focus lands: on the button, which is also what Enter then activates.
    wire: (shell) => shell.query<HTMLElement>('[data-modal="cancel"]'),
  }).then(() => {
    showing = false;
    pump();
    releaseIdleWaiters();
  });
}

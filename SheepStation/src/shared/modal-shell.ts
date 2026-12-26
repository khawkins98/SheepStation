/**
 * The one way this app puts a dialog on screen.
 *
 * It exists because `window.alert`, `window.confirm` and `window.prompt` do not work here and
 * never did. wry installs a `WKUIDelegate` implementing only the file-open panel, media-capture
 * permission and new-window creation; WebKit's contract for an unimplemented JS-panel method is
 * that the panel is never drawn and the call returns its dismissed value immediately. Measured
 * against a `WKWebView` carrying a delegate of that same shape: `prompt()` returned `null` and
 * `confirm()` returned `false`, with nothing drawn. So every native dialog in this app is a
 * silent branch that always goes the same way, and any dialog has to be built out of the page.
 *
 * Extracted at the second caller, not the first. The Work Disk dialog is a form with validation;
 * the volume dialogs are choices with no fields at all. Two shapes is what makes the seam here
 * honest rather than fitted to one case: this file owns only what both need -- the overlay, the
 * focus trap, Escape and Enter, the busy gate, and returning focus to whatever opened it -- and
 * knows nothing about what any particular dialog asks.
 *
 * Three things in here are load-bearing and easy to undo by accident:
 *
 * 1. **No `data-action` attributes, ever, anywhere inside a modal.** `bindEvents()` reattaches
 *    `handleAction` to *every* `[data-action]` in the whole document on each `render()`, and the
 *    Disks & CDs pane re-renders on a 3-second timer. A `data-action` inside a dialog that stays
 *    open therefore collects a fresh duplicate listener every three seconds, and each one fires.
 *    Modal controls are wired with direct listeners against `data-modal` instead. This is exactly
 *    the kind of thing the next person adds by reflex because every other button in the app has
 *    one.
 * 2. **Dismissal is a value, not an absence.** `cancelValue` is required, so a caller cannot
 *    write a dialog whose cancel path returns nothing and reads, from the outside, identically to
 *    an action that quietly failed. That was the bug this whole seam came out of (design spec
 *    4.4).
 * 3. **The busy gate distinguishes who is closing.** `resolveWith` closes with origin
 *    "programmatic" because it is the dialog acting on a decision it just accepted; everything
 *    else closes with origin "user". See `attemptModalClose` for why collapsing the two swallows
 *    a modal's own close and strands it in the DOM.
 */
import { escapeHtml } from "./escape.ts";
import { attemptModalClose, isModalCloseBlocked } from "./modal-busy-guard.ts";
import { ModalStack, type ModalStackEntry } from "./modal-stack.ts";
import { chooseOpener, openerSelector } from "./opener.ts";

/** Just the shape `isModalCloseBlocked` needs; main.ts's `storageBusy` satisfies it. */
export interface ModalBusyState {
  vmId: string;
  label: string;
}

/** What a dialog's own wiring is handed to finish, cancel, or reach into its body. */
export interface ModalShell<T> {
  /** Look inside this dialog only. Never `document.querySelector` from a modal's wiring: the
   *  Configuration window re-renders underneath and ids are not unique across a dialog and the
   *  page it covers. */
  query<E extends Element>(selector: string): E | null;
  /** Look up all matching elements inside this dialog only. */
  queryAll<E extends Element>(selector: string): E[];
  /** Finish with a decision the dialog itself reached. Always allowed through the busy gate. */
  resolveWith(value: T): void;
  /** Dismiss with `cancelValue`. Blocked while a storage operation is in flight. */
  cancel(): void;
  /** Whether a close/submit would be refused right now, for wiring that wants to check first. */
  isBlocked(): boolean;
  /**
   * Put focus somewhere inside this dialog. USE THIS, never a bare `el.focus()`.
   *
   * WebKit applies the CLICKED BUTTON's own focus after the click handler returns, so any
   * focus() called synchronously from a button's handler is silently undone a moment later. Both
   * times this dialog seam needed to move focus -- landing it when the dialog opens, and sending
   * it to a field a validator rejected -- the naive call was reverted, and both were measured
   * through the real webview rather than reasoned about. Deferring by one turn is the fix, and it
   * lives here so no caller has to know that.
   */
  focus(el: HTMLElement | null): void;
}

export interface ModalShellOptions<T> {
  /** Element id, so a second open replaces the first rather than stacking two overlays. */
  id: string;
  /** Heading text. Plain text; it is escaped here. Optional when `customPanel` supplies its own heading. */
  title?: string;
  /** Panel body innerHTML. The caller escapes anything interpolated into it. */
  body: string;
  /** Extra class on `.modal-overlay`, for dialog families with bespoke backdrop/animation rules. */
  overlayClass?: string;
  /** Custom `aria-labelledby` target id; defaults to `${id}-title`. */
  titleId?: string;
  /** When true, `body` renders directly inside the overlay instead of the standard `.modal-panel` chrome. */
  customPanel?: boolean;
  /** Extra class on `.modal-panel`, for per-dialog width or layout. */
  panelClass?: string;
  /** Extra class on `.modal-panel__body`, for a dialog whose body is itself the content (FAQ). */
  bodyClass?: string;
  /**
   * "alertdialog" for a dialog that reports something the user did not ask for (errors).
   * Defaults to "dialog".
   */
  role?: "dialog" | "alertdialog";
  /**
   * Space-separated ids inside `body` that describe the dialog, so a screen reader reads them
   * with the title when the dialog opens. Without it only the title and the focused control
   * are announced.
   */
  describedBy?: string;
  /**
   * The control that opened this dialog, so focus can be handed back when it closes.
   *
   * Pass it. Do not rely on the `document.activeElement` fallback for a dialog opened by a click:
   * WebKit applies the clicked button's focus AFTER the click handler returns, so at the moment
   * openModal runs, activeElement is still <body> and the opener is simply not knowable from the
   * document. Measured -- the hand-over dialog returned focus to <body> until its caller started
   * passing the event's target. The fallback exists for dialogs opened from something other than
   * a click.
   */
  opener?: HTMLElement | null;
  /** What Escape, Cancel, the close button and a backdrop click resolve with. Required. */
  cancelValue: T;
  /** Read live, not captured: a storage operation can start while the dialog is already up. */
  busy: () => ModalBusyState | null;
  /**
   * Wire the body's controls. Runs once, with the body already in the DOM. Return the element
   * focus should land on, or null to leave it on the panel.
   */
  wire: (shell: ModalShell<T>) => HTMLElement | null;
  /**
   * Enter pressed inside the dialog but not on a button. Optional: a dialog with no default
   * action leaves it out, and Enter then does nothing rather than guessing.
   */
  onSubmit?: (shell: ModalShell<T>) => void;
}

/**
 * A selector that will still find the opening control after `#app` has been rebuilt.
 *
 * The identity rules live in `shared/opener.ts` (unit-tested) so the Console decision panels and
 * the menus use the same ones. Returns null when the opener has no stable identity, in which case
 * focus simply is not restored -- which is the honest outcome, not a guess at a different button.
 */
function describeOpener(opener: HTMLElement | null): string | null {
  if (!opener) return null;
  return openerSelector({
    id: opener.id || undefined,
    action: opener.dataset?.action,
    dataId: opener.dataset?.id,
    volume: opener.dataset?.volume,
    device: opener.dataset?.device,
  }, (value) => CSS.escape(value));
}

/**
 * Remember who opened an overlay; the returned function finds that control again.
 *
 * The live element first, then its selector, because a re-render replaces the node but keeps
 * the button. `explicit` should be the event's target for anything opened by a click (see
 * `ModalShellOptions.opener`); without it this falls back to activeElement, never <body>.
 */
export function rememberOpener(explicit?: HTMLElement | null): {
  opener: HTMLElement | null;
  find: () => HTMLElement | null;
} {
  const opener = chooseOpener(
    explicit,
    document.activeElement as HTMLElement | null,
    document.body,
  );
  const selector = describeOpener(opener);
  return {
    opener,
    find: () => opener?.isConnected
      ? opener
      : selector
        ? document.querySelector<HTMLElement>(selector)
        : null,
  };
}

/**
 * The overlay's ARIA wiring: role, modality, its name and (optionally) its description.
 *
 * `describedBy` exists for the error dialog (#2573): with only aria-labelledby, VoiceOver read
 * "Something Went Wrong" and the OK button, and never the message saying what went wrong.
 * Pure so the attribute set is pinned by a unit test.
 */
export function dialogAriaAttributes(options: {
  role?: "dialog" | "alertdialog";
  titleId: string;
  describedBy?: string;
}): Array<[string, string]> {
  const attributes: Array<[string, string]> = [
    ["role", options.role ?? "dialog"],
    ["aria-modal", "true"],
    ["aria-labelledby", options.titleId],
  ];
  if (options.describedBy) attributes.push(["aria-describedby", options.describedBy]);
  return attributes;
}

/** Every dialog this window has open. See modal-stack.ts for the two failures it prevents. */
const openModals = new ModalStack();

export function openModal<T>(options: ModalShellOptions<T>): Promise<T> {
  return new Promise<T>((resolve) => {
    let settled = false;
    // Registered before anything else so a dialog already open under this id is settled through
    // its own dismiss (promise resolved with its cancel value, key listener removed) rather than
    // having its DOM pulled out from under it. Its opener gets focus back first, which is also
    // what makes rememberOpener below see the real opener instead of a button inside the old
    // overlay.
    const stackEntry: ModalStackEntry = {
      id: options.id,
      settle: () => dismiss(options.cancelValue),
    };
    openModals.open(stackEntry);
    // Anything else still holding the id was not opened through this seam; replace it as before.
    document.getElementById(options.id)?.remove();
    // <body> is not an opener, it is the absence of one -- and it is what activeElement reads as
    // during a click handler here. Treating it as an opener would "restore" focus to the page.
    // Remembered as a SELECTOR as well as an element, because the element usually does not
    // survive. render() rebuilds #app by assigning innerHTML, and the Disks & CDs pane re-renders
    // on a 3-second timer, so by the time a dialog closes the button that opened it is typically
    // a detached node -- `isConnected` false, `focus()` a no-op, focus silently left on <body>.
    // Measured: this is exactly what happened to the hand-over dialog. render() solves the same
    // problem the same way for its own focus restore; this mirrors that convention.
    const opener = rememberOpener(options.opener);
    const titleId = options.titleId ?? `${options.id}-title`;

    const overlay = document.createElement("div");
    overlay.id = options.id;
    overlay.className = options.overlayClass ? `modal-overlay ${options.overlayClass}` : "modal-overlay";
    for (const [name, value] of dialogAriaAttributes({
      role: options.role,
      titleId,
      describedBy: options.describedBy,
    })) overlay.setAttribute(name, value);
    if (options.customPanel) {
      overlay.innerHTML = options.body;
    } else {
      overlay.innerHTML = `
        <div class="modal-panel${options.panelClass ? ` ${options.panelClass}` : ""}">
          <div class="modal-panel__header">
            <h2 id="${titleId}">${escapeHtml(options.title ?? "")}</h2>
            <button class="btn-link modal-panel__close" data-modal="close" aria-label="Close">✕</button>
          </div>
          <div class="modal-panel__body${options.bodyClass ? ` ${options.bodyClass}` : ""}">${options.body}</div>
        </div>`;
      // Keep a dialog's final decisions visible while its explanation/fields scroll. At the
      // default Library height the graphics choices otherwise hide Start Mac below the fold.
      // Only the trailing, direct action group is a footer; nested groups remain body content.
      const body = overlay.querySelector<HTMLElement>(".modal-panel__body")!;
      const actions = body.lastElementChild;
      if (actions?.classList.contains("modal-panel__actions")) {
        body.parentElement!.appendChild(actions);
      }
    }
    document.body.appendChild(overlay);

    /** The real teardown. Every ending funnels through here, and it runs at most once. */
    const dismiss = (value: T) => {
      if (settled) return;
      settled = true;
      openModals.close(stackEntry);
      overlay.remove();
      document.removeEventListener("keydown", onKeyDown);
      // Back to whatever opened this, rather than dropping focus on <body>. The live element
      // first, then its selector, because a re-render replaces the node but keeps the button.
      opener.find()?.focus();
      resolve(value);
    };

    const shell: ModalShell<T> = {
      query: <E extends Element>(selector: string) => overlay.querySelector<E>(selector),
      queryAll: <E extends Element>(selector: string) => [...overlay.querySelectorAll<E>(selector)],
      resolveWith: (value: T) => {
        attemptModalClose("programmatic", options.busy(), () => dismiss(value));
      },
      cancel: () => {
        attemptModalClose("user", options.busy(), () => dismiss(options.cancelValue));
      },
      isBlocked: () => isModalCloseBlocked("user", options.busy()),
      focus: (el: HTMLElement | null) => focusLater(el),
    };

    /** The one deferred focus in this seam. See ModalShell.focus for why it cannot be direct. */
    const focusLater = (el: HTMLElement | null) => {
      setTimeout(() => {
        if (settled || !el?.isConnected) return;
        el.focus();
        if (el instanceof HTMLInputElement) el.select();
      }, 0);
    };

    const onKeyDown = (e: KeyboardEvent) => {
      // Each dialog listens on `document`, so a dialog underneath would otherwise answer the
      // same Escape and fight the top one for Tab focus.
      if (!openModals.isTop(stackEntry)) return;
      if (e.key === "Escape") {
        e.preventDefault();
        shell.cancel();
        return;
      }
      if (e.key === "Enter") {
        if (!overlay.contains(e.target as Node)) return;
        const target = e.target as HTMLElement;
        if (target.tagName === "BUTTON") {
          // Activate the focused button explicitly rather than trusting the browser to do it.
          // MEASURED in this webview: Enter on a focused <button> does NOT produce a click, so
          // relying on native activation left Enter on "Cancel" doing nothing at all -- the
          // dialog just sat there. preventDefault keeps a webview that DOES activate natively
          // from running it a second time.
          //
          // Note what this must not become: falling through to onSubmit when the focused control
          // is a button. That would make Enter on "Cancel" perform the action being declined.
          e.preventDefault();
          if (shell.isBlocked()) return;
          (target as HTMLButtonElement).click();
          return;
        }
        if (!options.onSubmit) return;
        e.preventDefault();
        if (shell.isBlocked()) return;
        options.onSubmit(shell);
        return;
      }
      if (e.key !== "Tab") return;
      // aria-modal is a claim that has to be honoured: without this, Tab walks straight out of
      // the dialog and into the window it is covering.
      const focusables = [...overlay.querySelectorAll<HTMLElement>(
        'button:not([disabled]), input:not([disabled]), select:not([disabled]), textarea:not([disabled]), a[href], [tabindex]:not([tabindex="-1"])',
      )];
      if (focusables.length === 0) return;
      const current = focusables.indexOf(document.activeElement as HTMLElement);
      const next = e.shiftKey
        ? (current <= 0 ? focusables.length - 1 : current - 1)
        : (current + 1) % focusables.length;
      e.preventDefault();
      focusables[next].focus();
    };
    document.addEventListener("keydown", onKeyDown);

    overlay.addEventListener("click", (e) => {
      if (e.target === overlay) shell.cancel();
    });
    // Wrapped, not passed bare: addEventListener would hand cancel() the MouseEvent as its first
    // argument, and any future signature change there would go unnoticed.
    // Both the header ✕ and a body Cancel button are wired here, so no dialog has to remember to
    // route its own dismissal through the busy gate.
    for (const el of overlay.querySelectorAll('[data-modal="close"], [data-modal="cancel"]')) {
      el.addEventListener("click", () => shell.cancel());
    }

    // Measured through the real webview: without the deferral inside focusLater, opening the Work
    // Disk dialog left activeElement on the "Create Work Disk…" button in the window BEHIND it,
    // with the dialog on screen and nothing focused inside it. Escape still worked, because that
    // listener is on `document` -- which is exactly why it survived review. The dialog looked
    // fine, and only a keyboard user fell out of it into the page the modal claims to block.
    //
    // showFaqModal used to have the same hazard and escaped it by accident (its focus call ran
    // after `await invoke("get_faq")`); it is built on this seam now (#2573).
    focusLater(options.wire(shell));
  });
}

/**
 * Wire a button that finishes the dialog with a fixed value -- the shape every plain choice has.
 * Do not use it for Cancel: `data-modal="cancel"` is already wired to the dismissal path above,
 * which is the one the busy gate is allowed to refuse outright.
 *
 * The click is checked against the busy gate before it resolves. The check has to be here rather
 * than left to `resolveWith`, because the two are genuinely different events: a person pressing
 * "Delete Permanently" while a storage operation is running must be refused, whereas the dialog
 * closing itself from inside that same operation must not be. The storage overlay stops the
 * mouse, but a tabbed-to button and Enter still reach this handler.
 *
 * Throws if the selector is not in the body. A missing button that silently does nothing is the
 * precise failure this whole seam exists to eliminate, so it must not be possible to ship one.
 */
export function wireModalChoice<T>(
  shell: ModalShell<T>,
  choice: string,
  value: T,
): HTMLElement {
  const el = shell.query<HTMLElement>(`[data-modal="${choice}"]`);
  if (!el) throw new Error(`modal choice "${choice}" is not in the dialog body`);
  el.addEventListener("click", () => {
    if (shell.isBlocked()) return;
    shell.resolveWith(value);
  });
  return el;
}

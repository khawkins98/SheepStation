/**
 * Asking a yes/no question, or for a line of text.
 *
 * `window.confirm` and `window.prompt` do not work in this webview and never did -- wry's
 * `WKUIDelegate` implements no JS-panel methods, and WebKit's contract for an unimplemented one
 * is that nothing is drawn and the call returns its dismissed value immediately. Measured:
 * `confirm()` returns `false`, `prompt()` returns `null`. See modal-shell.ts for the full note.
 *
 * The consequence is worse than a missing dialog. A `confirm()` that always answers "no" makes
 * every guarded action take the refusing branch forever, so the feature behind it looks like one
 * that simply does not work -- and where the guard protected something reachable only through it,
 * such as deleting a Mac, the action became unreachable rather than merely awkward (#1015).
 *
 * These two build on `openModal`, so they inherit the overlay, focus trap, Escape, the busy gate
 * and focus restore. What they add is the part every call site was otherwise about to repeat:
 * an actions row with the right button order, and a text field with validation that keeps the
 * dialog open rather than reporting a rejection after the fact.
 *
 * They deliberately do NOT provide default copy. A dialog titled "Confirm" asking "Are you
 * sure?" is what the native ones gave us, and it is not worth reproducing; every caller passes a
 * title and body that name what will happen.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";
import { openModal, wireModalChoice, type ModalBusyState } from "./modal-shell.ts";

export interface AskConfirmOptions {
  /** Element id for the overlay, so a second open replaces the first. */
  id: string;
  title: string;
  /** Body HTML above the buttons. The caller escapes anything interpolated into it. */
  body: string;
  /** Names the action, e.g. "Delete Permanently". Never "OK". */
  confirmLabel: string;
  cancelLabel?: string;
  /**
   * Irreversible? Then the confirm button is styled as destructive, and Enter does NOT press it.
   * Same rule the Remove This Disk dialog already follows: the destructive choice is last and is
   * never what a stray Return key does.
   */
  destructive?: boolean;
  opener?: HTMLElement | null;
  busy: () => ModalBusyState | null;
}

/**
 * The actions row, as HTML.
 *
 * Pure and exported so the button order, labelling and destructive styling can be tested without
 * a DOM -- those are the parts that carry the safety property, not the plumbing around them.
 */
export function renderConfirmActions(options: {
  confirmLabel: string;
  cancelLabel?: string;
  destructive?: boolean;
}): string {
  const confirmClass = options.destructive
    ? "btn btn-secondary btn-danger-hover"
    : "btn btn-primary";
  return `
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">${
          escapeHtml(options.cancelLabel ?? "Cancel")
        }</button>
        <button class="${confirmClass}" data-modal="confirm">${
          escapeHtml(options.confirmLabel)
        }</button>
      </div>`;
}

/** Whether Enter should press the confirm button. Never for an irreversible action. */
export function enterConfirms(destructive?: boolean): boolean {
  return !destructive;
}

/**
 * Ask a yes/no question. Resolves false on Escape, Cancel, the close button or a backdrop click.
 *
 * False therefore means "the user did not agree", which is the same thing every caller's old
 * `!confirm(...)` guard meant -- so a call site converts by awaiting this and keeping its guard.
 */
export function askConfirm(options: AskConfirmOptions): Promise<boolean> {
  return openModal<boolean>({
    id: options.id,
    title: options.title,
    cancelValue: false,
    opener: options.opener,
    busy: options.busy,
    body: `${options.body}${renderConfirmActions(options)}`,
    onSubmit: enterConfirms(options.destructive)
      ? (shell) => shell.resolveWith(true)
      : undefined,
    wire: (shell) => {
      const confirm = wireModalChoice(shell, "confirm", true);
      // Focus the safe choice for a destructive question, so the dangerous button is never
      // one stray Return away, and the action itself otherwise.
      return options.destructive
        ? shell.query<HTMLElement>('[data-modal="cancel"]') ?? confirm
        : confirm;
    },
  });
}

export interface AskTextOptions {
  id: string;
  title: string;
  /** Body HTML above the field. The caller escapes anything interpolated into it. */
  body: string;
  /** Label for the field. Plain text; escaped here. */
  label: string;
  initial?: string;
  confirmLabel: string;
  cancelLabel?: string;
  /** Extra attributes for the input, e.g. `type="number" min="1"`. Trusted, not escaped. */
  inputAttrs?: string;
  /**
   * Reject a value and say why, or return null to accept. Runs on the trimmed value.
   *
   * A rejection keeps the dialog open with the message shown next to the field. The alternative
   * -- accept, close, then report the problem as a failure afterwards -- is what makes a refusal
   * read as something having gone wrong.
   */
  validate?: (value: string) => string | null;
  opener?: HTMLElement | null;
  busy: () => ModalBusyState | null;
}

export type AskTextOutcome =
  | { ok: true; value: string }
  | { ok: false; error: string };

/**
 * What a submitted value means. Pure, so the trimming and validation contract is testable.
 *
 * Empty is always a rejection: every current caller wants a name or a size, and a dialog that
 * accepts "" would hand its caller a value it then has to second-guess.
 */
export function askTextOutcome(
  raw: string,
  validate?: (value: string) => string | null,
): AskTextOutcome {
  const value = raw.trim();
  if (!value) return { ok: false, error: "Type something first." };
  const rejection = validate?.(value);
  return rejection ? { ok: false, error: rejection } : { ok: true, value };
}

/** Ask for a line of text. Resolves null if the user backed out. */
export function askText(options: AskTextOptions): Promise<string | null> {
  const fieldId = `${options.id}-field`;
  const errorId = `${options.id}-error`;
  return openModal<string | null>({
    id: options.id,
    title: options.title,
    cancelValue: null,
    opener: options.opener,
    busy: options.busy,
    body: `
      ${options.body}
      <div class="form-group">
        <label for="${escapeAttr(fieldId)}">${escapeHtml(options.label)}</label>
        <input class="input" id="${escapeAttr(fieldId)}" value="${
          escapeAttr(options.initial ?? "")
        }"${options.inputAttrs ? ` ${options.inputAttrs}` : ""} />
        <p class="ss-text-muted" id="${escapeAttr(errorId)}" role="alert"></p>
      </div>
      ${renderConfirmActions(options)}`,
    onSubmit: (shell) => submitAskText(shell, fieldId, errorId, options.validate),
    wire: (shell) => {
      const field = shell.query<HTMLInputElement>(`#${fieldId}`);
      shell.query<HTMLElement>('[data-modal="confirm"]')?.addEventListener("click", () => {
        if (shell.isBlocked()) return;
        submitAskText(shell, fieldId, errorId, options.validate);
      });
      return field;
    },
  });
}

/** Shared by Enter and the confirm button, so both answer a rejection the same way. */
function submitAskText(
  shell: { query: <E extends Element>(s: string) => E | null; resolveWith: (v: string | null) => void; focus: (el: HTMLElement | null) => void },
  fieldId: string,
  errorId: string,
  validate?: (value: string) => string | null,
): void {
  const field = shell.query<HTMLInputElement>(`#${fieldId}`);
  const outcome = askTextOutcome(field?.value ?? "", validate);
  const error = shell.query<HTMLElement>(`#${errorId}`);
  if (!outcome.ok) {
    if (error) error.textContent = outcome.error;
    shell.focus(field);
    return;
  }
  if (error) error.textContent = "";
  shell.resolveWith(outcome.value);
}

/**
 * Which dialogs are open, in the order they opened.
 *
 * `openModal` puts every dialog's key handler on `document`, so without a shared record two
 * things went wrong (2026-12 hardening sweep):
 *
 * 1. Reopening an id that was still open removed the first overlay's DOM and nothing else. Its
 *    promise never settled and its key handler stayed on `document`, where it kept finding the
 *    detached overlay's controls and calling `preventDefault()` on every Tab in the window.
 * 2. A dialog opened over another (the MCP consent prompt arrives unasked) shared Escape and Tab
 *    with the one underneath: one Escape cancelled both, and the older handler pulled focus back
 *    out of the newer dialog so Tab could never reach its later buttons.
 *
 * Pure (no DOM) so both rules are pinned by a unit test; modal-shell.ts owns the DOM side.
 */
export interface ModalStackEntry {
  /** The overlay's element id. At most one entry per id is ever open. */
  readonly id: string;
  /**
   * Tear the dialog down and settle its promise with its cancel value. Must be unconditional
   * (not routed through the busy gate): it is only called when the overlay is being replaced
   * regardless, so a refused close would recreate the orphan this exists to prevent.
   */
  readonly settle: () => void;
}

export class ModalStack {
  private entries: ModalStackEntry[] = [];

  /**
   * Record a dialog as open and topmost, first settling any dialog already open under the same
   * id so the replaced one cancels properly instead of being orphaned.
   */
  open(entry: ModalStackEntry): void {
    for (const stale of this.entries.filter((e) => e.id === entry.id)) {
      stale.settle();
      // A settle() that forgot to close() must not leave the stale entry on top forever.
      this.close(stale);
    }
    this.entries.push(entry);
  }

  /** Forget a dialog. Safe to call twice; every ending of a dialog funnels through here. */
  close(entry: ModalStackEntry): void {
    this.entries = this.entries.filter((e) => e !== entry);
  }

  /** Only the topmost dialog may act on a key press. */
  isTop(entry: ModalStackEntry): boolean {
    return this.entries.length > 0 && this.entries[this.entries.length - 1] === entry;
  }

  get depth(): number {
    return this.entries.length;
  }
}

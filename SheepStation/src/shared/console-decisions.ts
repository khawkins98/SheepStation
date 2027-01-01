/**
 * The Console's two lifecycle choices: what to do when its window closes on a running Mac, and
 * the Power button's Sleep or Wake / Restart / Shut Down / Force Stop.
 *
 * Pure rendering and key routing, extracted from main.ts so the copy and the keyboard contract run
 * under vitest. main.ts still owns the overlay, the listeners and what each decision does; nothing
 * here starts, stops or signals a Mac.
 *
 * The `data-close-decision` / `data-power-decision` values and the overlay ids are hooks the
 * webview specs click (`smoke.spec.ts`); keep them stable.
 */
import { escapeHtml } from "./escape.ts";

export type ConsoleCloseDecision = "keep-running" | "suspend" | "restart" | "shutdown" | "force-stop" | "cancel";
export type ConsolePowerDecision = "sleep" | "wake" | "restart" | "shutdown" | "force-stop" | "cancel";

/**
 * Inner HTML of the close-decision panel.
 *
 * Plain words for a newcomer: "the Mac", "Mac OS", "this window". The earlier copy said "guest",
 * "Classic Mac OS", "terminate emulation" and "the Mac's Power key", which describe the emulator
 * rather than the choice. The mechanism did not change: Shut Down still presses the emulated
 * Power key and Force Stop still ends the emulator process.
 */
export function renderConsoleCloseDecision(
  vmName: string,
  options?: { canRestart?: boolean; canSuspend?: boolean },
): string {
  const includeRestart = Boolean(options?.canRestart);
  return `
      <div class="modal-panel console-close-panel">
        <div class="console-close-panel__body">
          <div class="console-close-panel__copy">
            <span class="console-close-panel__eyebrow">${escapeHtml(vmName)} is running</span>
            <h2 id="console-close-title">What should this Mac do?</h2>
            <p id="console-close-description">Closing this window does not have to turn the Mac off. You can leave it running, shut it down safely from Mac OS, or force it to stop.</p>
          </div>
          <div class="console-close-panel__choices">
            <button class="console-close-choice console-close-choice--primary" data-close-decision="keep-running">
              <strong>Close Window &amp; Keep Running</strong><span>Close only this display. In Mac List, select this Mac and choose Open Mac to return.</span>
            </button>
            ${options?.canSuspend === false ? "" : `<button class="console-close-choice" data-close-decision="suspend">
              <strong>Suspend &amp; Close</strong><span>Save this Mac's memory and disk state to a snapshot, then stop cleanly.</span>
            </button>`}
            ${includeRestart ? `<button class="console-close-choice" data-close-decision="restart">
              <strong>Restart &amp; Keep Open</strong><span>Ask Mac OS to close its files and restart in place.</span>
            </button>` : ""}
            <button class="console-close-choice" data-close-decision="shutdown">
              <strong>Shut Down &amp; Close</strong><span>Ask Mac OS to shut down, so it can close its files and disks first.</span>
            </button>
            <button class="console-close-choice console-close-choice--danger" data-close-decision="force-stop">
              <strong>Force Stop &amp; Close</strong><span>Stop the Mac immediately, like pulling the plug. Unsaved work on the Mac may be lost.</span>
            </button>
          </div>
        </div>
        <div class="console-close-panel__footer">
          <button class="btn btn-secondary" data-close-decision="cancel">Cancel</button>
        </div>
      </div>`;
}

/**
 * Inner HTML of the Power panel. Labels match `powerActions()` (Sleep or Wake, Restart, Shut Down,
 * Force Stop).
 *
 * Sleep/Wake (#46) lives here rather than as its own header button: every full-width button in a
 * running Mac's header adds a row, and a separate Sleep row made the detail pane scroll at the
 * Library's 1000x720 default (golden `return`). It is listed first because it is the one choice
 * that neither stops Mac OS nor risks unsaved work.
 */
export function renderConsolePowerDecision(vmName: string, canRestart = true, sleeping = false): string {
  return `
      <div class="modal-panel console-close-panel">
        <div class="console-close-panel__body">
          <div class="console-close-panel__copy">
            <span class="console-close-panel__eyebrow">${escapeHtml(vmName)} is running</span>
            <h2 id="console-power-title">Power</h2>
            <p id="console-power-description">${canRestart
              ? "Restart or shut down through Mac OS, so it can close its files and disks first. Use Force Stop only when the Mac does not respond."
              : "Shut down through Mac OS, so it can close its files and disks first. Use Force Stop only when the Mac does not respond."}</p>
          </div>
          <div class="console-close-panel__choices">
            ${sleeping
              ? `<button class="console-close-choice" data-power-decision="wake">
              <strong>Wake</strong><span>Carry on from where this Mac was paused.</span>
            </button>`
              : `<button class="console-close-choice" data-power-decision="sleep">
              <strong>Sleep</strong><span>Pause this Mac where it is. Its display goes dark and it stops using your Mac's processor until you wake it.</span>
            </button>`}
            ${canRestart ? `<button class="console-close-choice" data-power-decision="restart">
              <strong>Restart</strong><span>Ask Mac OS to close its files and restart in place inside this window.</span>
            </button>` : ""}
            <button class="console-close-choice" data-power-decision="shutdown">
              <strong>Shut Down</strong><span>Ask Mac OS to close its files and disks, then turn off.</span>
            </button>
            <button class="console-close-choice console-close-choice--danger" data-power-decision="force-stop">
              <strong>Force Stop</strong><span>Stop the Mac immediately, like pulling the plug. Unsaved work on the Mac may be lost.</span>
            </button>
          </div>
        </div>
        <div class="console-close-panel__footer">
          <button class="btn btn-secondary" data-power-decision="cancel">Cancel</button>
        </div>
      </div>`;
}

/** What a key press inside a decision panel should do. `index` is into the panel's buttons. */
export type DecisionKeyAction =
  | { kind: "cancel" }
  | { kind: "activate"; index: number }
  | { kind: "focus"; index: number }
  | { kind: "none" };

/**
 * Route a key press inside a decision panel: Escape cancels, Return/Enter activates the focused
 * choice, Tab and Shift-Tab wrap within the panel.
 *
 * Why Enter is handled here at all: in this WKWebView, Enter on a focused `<button>` does NOT
 * produce a click (measured for the dialog seam, see `modal-shell.ts`). Before this, a keyboard
 * user could Tab to "Shut Down & Close" and press Return with nothing happening. Space was the
 * only way in. Enter activates the FOCUSED choice only; with nothing focused it does nothing,
 * so it can never pick a lifecycle action the user did not land on.
 *
 * `current` is the focused button's index, or -1 when focus is elsewhere.
 */
export function decisionKeyAction(
  key: string,
  shiftKey: boolean,
  current: number,
  count: number,
): DecisionKeyAction {
  if (key === "Escape") return { kind: "cancel" };
  if (key === "Enter") return current >= 0 && current < count ? { kind: "activate", index: current } : { kind: "none" };
  if (key !== "Tab" || count === 0) return { kind: "none" };
  const index = shiftKey
    ? (current <= 0 ? count - 1 : current - 1)
    : (current + 1) % count;
  return { kind: "focus", index };
}

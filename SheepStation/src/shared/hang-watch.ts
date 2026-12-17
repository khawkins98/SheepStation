/**
 * Non-blocking banner for sustained masked-DEC guest hangs (`hang_state` console event).
 *
 * Rules:
 * - Shows only when the emulator reports `hanging: true` and the user has not dismissed
 *   the current episode via Wait.
 * - Auto-dismisses when `hanging: false` arrives, when the Mac enters sleep, or when the
 *   Mac exits or restarts.
 * - Offers Wait, Restart (when supported), and Force Stop (routing through the existing
 *   FORCE_STOP_NOTE confirmation modal; never stops the Mac directly).
 * - Copy uses "Mac" (never "VM"), zero em dashes, and no paths or PIDs.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";
import { FORCE_STOP_NOTE } from "./shutdown-stall.ts";

export interface HangWatchEpisode {
  hanging: boolean;
  reason: string;
  dismissed: boolean;
}

export interface HangWatchView {
  visible: boolean;
  heading: string;
  copy: string;
  forceStopNote: string;
  canRestart: boolean;
  reason: string;
}

export const HANG_WATCH_HEADING = "Mac OS 9 may have stopped responding";
export const HANG_WATCH_COPY =
  "This Mac has not serviced timer interrupts for 10 seconds. " +
  "You can wait for it to recover, restart it, or force stop it.";

const HIDDEN: HangWatchView = {
  visible: false,
  heading: "",
  copy: "",
  forceStopNote: "",
  canRestart: false,
  reason: "",
};

export function renderHangWatchNotice(
  vmId: string,
  view: HangWatchView,
  placement: "console" | "library" = "library",
): string {
  if (!view.visible) return "";
  const idAttr = escapeAttr(vmId);
  const body = `<span><strong>${escapeHtml(view.heading)}.</strong> ${escapeHtml(view.copy)}
      <span class="shutdown-stall-notice__note">${escapeHtml(view.forceStopNote)}</span></span>`;
  const waitBtn = `<button class="btn btn-secondary btn-sm" data-action="hang-wait" data-id="${idAttr}">Wait</button>`;
  const restartBtn = view.canRestart
    ? `<button class="btn btn-secondary btn-sm" data-action="restart" data-id="${idAttr}">Restart</button>`
    : "";
  const forceBtn = `<button class="btn btn-secondary btn-sm" data-action="force-stop" data-id="${idAttr}">Force Stop…</button>`;
  const actions = `${waitBtn}${restartBtn}${forceBtn}`;
  const cls = placement === "library"
    ? "error-banner engine-warning shutdown-stall-notice hang-watch-notice"
    : "console-initialize-notice shutdown-stall-notice hang-watch-notice";
  return `
    <div class="${cls}" role="status" aria-live="polite" data-hang-watch="${escapeAttr(view.reason || "hanging")}">
      ${body}
      ${placement === "library" ? `<span class="error-banner__actions">${actions}</span>` : actions}
    </div>`;
}

export class HangWatchTracker {
  private readonly episodes = new Map<string, HangWatchEpisode>();

  private isVisible(ep: HangWatchEpisode | undefined): boolean {
    return Boolean(ep && ep.hanging && !ep.dismissed);
  }

  setHangState(vmId: string, hanging: boolean, reason = ""): boolean {
    const wasVisible = this.isVisible(this.episodes.get(vmId));
    if (!hanging) {
      this.episodes.delete(vmId);
      return wasVisible;
    }
    const prev = this.episodes.get(vmId);
    const next: HangWatchEpisode = {
      hanging: true,
      reason,
      dismissed: prev?.hanging ? prev.dismissed : false,
    };
    this.episodes.set(vmId, next);
    return !wasVisible && this.isVisible(next);
  }

  setSleeping(vmId: string, sleeping: boolean): boolean {
    if (!sleeping) return false;
    return this.clear(vmId);
  }

  dismissForWait(vmId: string): boolean {
    const ep = this.episodes.get(vmId);
    if (!ep || !ep.hanging || ep.dismissed) return false;
    ep.dismissed = true;
    return true;
  }

  clear(vmId: string): boolean {
    const wasVisible = this.isVisible(this.episodes.get(vmId));
    this.episodes.delete(vmId);
    return wasVisible;
  }

  view(vmId: string, canRestart = true): HangWatchView {
    const ep = this.episodes.get(vmId);
    if (!this.isVisible(ep)) return HIDDEN;
    return {
      visible: true,
      heading: HANG_WATCH_HEADING,
      copy: HANG_WATCH_COPY,
      forceStopNote: FORCE_STOP_NOTE,
      canRestart,
      reason: ep!.reason,
    };
  }
}

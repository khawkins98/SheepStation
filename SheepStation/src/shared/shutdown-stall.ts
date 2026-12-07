/**
 * #3013 Part 2: what the app says when a Shut Down it asked for has not powered the Mac off.
 *
 * Technical: the supervisor's `get_shutdown_watch` (src-tauri/src/shutdown_watch.rs) reports
 * when this run's Shut Down was requested and, from lines the emulator already prints, whether
 * Mac OS 9's "Software Update Engine" was seen running since. Mac OS 9.2.2 enables a weekly
 * Software Update check at first boot; while its Engine runs, a confirmed Shut Down clears the
 * dialog and the Mac keeps running (measured: still running 240 s later).
 * Plain: the user used to see a 4-5 s toast and then a Mac that silently did not shut down.
 *
 * Rules this module keeps, so a later edit does not widen them:
 * - Nothing shows before the supervisor's threshold (`stallAfterMs`, 60 s): a healthy Shut Down
 *   takes seconds and must never see this.
 * - The Software Update words appear only for the supervisor's `software-update` cause (Engine
 *   sampled after the request, panel app not seen); every other stall gets the generic copy.
 *   That cause is an observation, not proof the Engine is why.
 * - It offers Force Stop through the existing confirmation (`data-action="force-stop"`). It
 *   never stops the Mac itself.
 * - Copy carries no paths, pids or log lines: it also appears in the Library.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";

/** The supervisor's `get_shutdown_watch` reply. */
export interface ShutdownWatchView {
  requestedAtMs: number;
  stallAfterMs: number;
  dialogCleared: boolean;
  cause: "software-update" | "unknown" | string;
}

export type ShutdownStallKind = "none" | "software-update" | "generic";

export interface ShutdownStallView {
  kind: ShutdownStallKind;
  heading: string;
  copy: string;
  /** What Force Stop costs, said before the user chooses it. */
  forceStopNote: string;
}

export const SOFTWARE_UPDATE_COPY =
  "Mac OS is checking for software updates and won't shut down until it finishes. " +
  "You can turn this off in Control Panels > Software Update.";

export const GENERIC_STALL_COPY =
  "Mac OS has not shut down yet. If a dialog is open in the Mac, finish it, " +
  "then try Special > Shut Down inside Mac OS.";

export const FORCE_STOP_NOTE =
  "Force Stop ends it now. Anything not yet saved in the Mac is lost, and its disk is left " +
  "marked as not shut down cleanly, so Mac OS may check it the next time it starts.";

const NONE: ShutdownStallView = { kind: "none", heading: "", copy: "", forceStopNote: "" };

/** Whether, and how, to describe a pending Shut Down at `nowMs`. */
export function shutdownStallView(
  name: string,
  watch: ShutdownWatchView | null | undefined,
  nowMs: number,
): ShutdownStallView {
  if (!watch || !(watch.stallAfterMs > 0)) return NONE;
  if (nowMs - watch.requestedAtMs < watch.stallAfterMs) return NONE;
  const heading = `${name} is still running`;
  if (watch.cause === "software-update") {
    return { kind: "software-update", heading, copy: SOFTWARE_UPDATE_COPY, forceStopNote: FORCE_STOP_NOTE };
  }
  return { kind: "generic", heading, copy: GENERIC_STALL_COPY, forceStopNote: FORCE_STOP_NOTE };
}

/**
 * The persistent notice: the Console's notice stack (`console`) or the Library's banner row
 * (`library`, styled as the amber warning banner, not the red error one). Empty when none.
 */
export function renderShutdownStallNotice(
  vmId: string,
  view: ShutdownStallView,
  placement: "console" | "library" = "console",
): string {
  if (view.kind === "none") return "";
  const body = `<span><strong>${escapeHtml(view.heading)}.</strong> ${escapeHtml(view.copy)}
      <span class="shutdown-stall-notice__note">${escapeHtml(view.forceStopNote)}</span></span>`;
  const button = `<button class="btn btn-secondary btn-sm" data-action="force-stop" data-id="${escapeAttr(vmId)}">Force Stop…</button>`;
  const cls = placement === "library"
    ? "error-banner engine-warning shutdown-stall-notice"
    : "console-initialize-notice shutdown-stall-notice";
  return `
    <div class="${cls}" role="status" aria-live="polite" data-shutdown-stall="${escapeAttr(view.kind)}">
      ${body}
      ${placement === "library" ? `<span class="error-banner__actions">${button}</span>` : button}
    </div>`;
}

/**
 * Per-Mac state for one window: the supervisor's last reply and the kind last shown. `update`
 * answers whether the window must re-render. It compares with what was last SHOWN, not the
 * previous reply, because the bound passing changes the answer while the reply stays identical.
 * It holds no timer and no stop path: it can only describe.
 */
export class ShutdownStallTracker {
  private readonly watches = new Map<string, ShutdownWatchView>();
  private readonly shown = new Map<string, ShutdownStallKind>();

  update(vmId: string, name: string, watch: ShutdownWatchView | null, nowMs: number): boolean {
    if (watch) this.watches.set(vmId, watch);
    else this.watches.delete(vmId);
    const kind = this.view(vmId, name, nowMs).kind;
    const changed = kind !== (this.shown.get(vmId) ?? "none");
    this.shown.set(vmId, kind);
    return changed;
  }

  view(vmId: string, name: string, nowMs: number): ShutdownStallView {
    return shutdownStallView(name, this.watches.get(vmId), nowMs);
  }

  /** The Mac stopped: nothing it said applies to its next run. */
  clear(vmId: string): void {
    this.watches.delete(vmId);
    this.shown.delete(vmId);
  }
}

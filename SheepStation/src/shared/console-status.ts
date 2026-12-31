/**
 * What the Console's display area says before the guest's screen arrives, and how its notices
 * are laid out (dogfood roundup 2026-10-26, items 4-6).
 *
 * Item 4: the Console drew each notice (the display-connection fallback, the "Initialize is
 * expected" notice) as its own absolutely-positioned card pinned to the same bottom edge, so two
 * at once overlapped. They now go into one bottom-anchored stack that grows upwards. This changes
 * LAYOUT only; whether a given notice shows is still decided by its own module.
 *
 * Item 5: a launch queued behind another emulator run on this host (the host-wide boot lock or
 * benchmark lease) has no emulator yet, so its display connection fails and the Console used to say
 * "Interactive display unavailable". The supervisor now reports the launcher's own wait line, and
 * while it stands the Console says the Mac is waiting instead. That state proves only that the
 * launcher printed a wait line and has printed nothing since; it does not say how long the wait is.
 *
 * Item 6: the "This Mac is starting / press Ctrl-F5" hints used to be a full-window overlay the
 * Library drew over itself after Start, dismissed only when a display arrived or after 90 s. A
 * queued launch that was force-stopped never produced a display, so the Library stayed covered
 * while the Mac read Stopped. The hints now live in the Console's own connecting status, which
 * exists only while that Mac is running there, so stop, force stop and a failed launch clear them
 * with the same render that shows "stopped".
 *
 * #2979: the packaged app's boots now wait at most about a minute for a shared boot token, and the
 * launcher reports why (`[BOOT-ADMISSION]` lines, parsed in core/src/boot_admission.rs). The
 * waiting copy says why and for how long, the panel offers Cancel, and a wait that runs out is a
 * named refusal ("did not start") rather than a Mac that silently reads Stopped. A token is held
 * for a Mac's WHOLE run, not just its start, so the shared-cap copy says "shuts down", not
 * "finishes starting".
 */

/** The supervisor's `launch-queue` event / `get_launch_queue_state` reply. */
export interface LaunchQueueState {
  waiting: boolean;
  /** The other run's `--purpose` text, when the launcher printed it. A hint, not an identity. */
  purpose?: string | null;
  /** #2979 admission reason: `shared-cap`, `exclusive` or `stale`. Absent for older wait lines. */
  reason?: string | null;
  /** The launcher's wait bound in seconds; present only for the app's bounded wait. */
  boundS?: number | null;
  /** The shared token cap (NS_BOOT_SHARED_MAX) the launcher reported. */
  max?: number | null;
  /** The launcher refused the start because the bounded wait ran out. */
  timedOut?: boolean;
  /** Wall-clock ms when the supervisor first saw the bounded wait (the countdown's origin). */
  waitingSinceMs?: number | null;
  /** The launcher exited before admission for another reason (third review of PR 2996). */
  failed?: boolean;
  /** After admission, the emulator exited fail-closed with EX_SOFTWARE (exit 70, #3512). */
  runtimeFailed?: boolean;
  /** True when the EX_SOFTWARE exit accompanied a fatal same-PID Restart failure. */
  restartFailed?: boolean;
  exitCode?: number | null;
  /** Set instead of `exitCode` when a signal ended the run, e.g. `signal 9 (SIGKILL)`. */
  exitSignal?: string | null;
  /** The launcher's last line, for diagnostics only: never put into user-facing copy. */
  lastLine?: string | null;
  /** The disk was busy: `mac`, `macos`, `self`, or `unknown` when the engine cannot tell. */
  diskInUse?: string | null;
}

/**
 * Who is using a disk of this Mac and what to do. Never names a cause the engine did not see.
 *
 * It can be any disk the engine opens for writing, so the copy does not say "system disk". `mac`
 * means some engine has the file open, which can be this same Mac's last run. An image attached
 * without a volume does not show in the Finder, only in Disk Utility.
 */
function diskInUseCopy(holder: string): string {
  switch (holder) {
    case "mac":
      return "One of its disks is in use by another Mac in SheepStation, or by an earlier run of this Mac that is still closing. Shut that Mac down or wait for it to close, then start this Mac again.";
    case "macos":
      return "One of its disks is in use by macOS. Eject the disk in the Finder, or in Disk Utility if the Finder does not show it, then start this Mac again.";
    case "self":
      return "The same disk image is set as both of its disks. Remove one of the two, then start this Mac again.";
    default:
      return "One of its disks is in use by another program. Close that program, then start this Mac again.";
  }
}

export type ConsoleTransportState = "idle" | "connecting" | "connected" | "failed";

export interface TransportStatusView {
  /** The display-area status panel is hidden (the guest's screen is showing). */
  hidden: boolean;
  heading: string;
  copy: string;
  /** Show the mouse-release and full-screen key hints. Only while really starting. */
  keyHints: boolean;
  /** Show the "Emulator Window" fallback notice. Pointless while no emulator exists yet. */
  fallbackNotice: boolean;
  /** Offer Cancel: the launch is queued and no guest exists yet, so stopping loses nothing. */
  cancel: boolean;
}

export const LAUNCH_QUEUE_HEADING = "Waiting for another emulator run on this Mac to finish…";

export function launchQueueCopy(purpose?: string | null): string {
  const named = purpose?.trim();
  return named
    ? `The other run is “${named}”. This Mac starts on its own when it finishes.`
    : "This Mac starts on its own when it finishes.";
}

/** "1 minute", "90 seconds", "2 minutes": the bound as a person would say it. */
export function waitBoundPhrase(boundS: number): string {
  if (boundS >= 60 && boundS % 60 === 0) {
    const minutes = boundS / 60;
    return minutes === 1 ? "1 minute" : `${minutes} minutes`;
  }
  return boundS === 1 ? "1 second" : `${boundS} seconds`;
}

function runningMacs(max?: number | null): string {
  return max && max > 0
    ? `${max} ${max === 1 ? "Mac is" : "Macs are"} already running on this computer, the most it runs at once.`
    : "The most Macs this computer runs at once are already running.";
}

/**
 * Whole seconds left of the bounded wait, counted from the supervisor's `waitingSinceMs`, or the
 * full bound when that is unknown. Clamped to 0..boundS: a clock step backwards cannot add time,
 * and a late timeout line never shows a negative count. Null when the wait is not bounded.
 */
export function waitRemainingS(queue: LaunchQueueState, nowMs: number): number | null {
  if (!queue.boundS) return null;
  const since = queue.waitingSinceMs ?? nowMs;
  const left = Math.ceil(queue.boundS - (nowMs - since) / 1000);
  return Math.min(queue.boundS, Math.max(0, left));
}

/** Start a once-a-second refresh for the countdown; returns its stop function. */
export function startCountdown(tick: () => void, intervalMs = 1000): () => void {
  const timer = setInterval(tick, intervalMs);
  return () => clearInterval(timer);
}

/** Heading and copy for the app's bounded admission wait; null for an older unbounded wait line. */
export function admissionWaitView(
  queue: LaunchQueueState,
  nowMs: number = Date.now(),
): { heading: string; copy: string } | null {
  if (!queue.reason || !queue.boundS) return null;
  const remaining = waitRemainingS(queue, nowMs) ?? queue.boundS;
  const within = remaining > 0 ? `in the next ${waitBoundPhrase(remaining)}` : "in the next few seconds";
  switch (queue.reason) {
    case "shared-cap":
      return {
        heading: "Waiting for another Mac to shut down…",
        copy: `${runningMacs(queue.max)} This Mac starts on its own if one shuts down ${within}.`,
      };
    case "exclusive":
      return {
        heading: "Waiting for a test run on this computer…",
        copy: `A development test run is using this computer by itself. This Mac starts on its own if it finishes ${within}.`,
      };
    case "stale":
      return {
        heading: "Clearing up after a Mac that quit unexpectedly…",
        copy: `It is still holding a place on this computer. This Mac starts on its own if that place frees up ${within}.`,
      };
    default:
      return null;
  }
}

/** What to say when the launcher or emulator exited fail-closed rather than stopping cleanly. */
export function admissionTimeoutView(name: string, queue: LaunchQueueState | null | undefined): { heading: string; copy: string } {
  const bound = waitBoundPhrase(queue?.boundS || 60);
  // The launcher/emulator's raw last line (queue.lastLine) can carry paths and pids, so it is NOT
  // shown here: this copy is also the Library banner. It stays in the Console's Activity log,
  // the Mac's log file and the supervisor's record (fourth review of PR 2996).
  if (queue?.runtimeFailed) {
    const exit = queue.exitCode != null ? ` (exit ${queue.exitCode})` : "";
    return {
      heading: queue.restartFailed ? `${name} could not restart` : `${name} stopped with a software error`,
      copy: `The emulator stopped safely instead of continuing in a partial state${exit}. Start this Mac again; if this keeps happening, this Mac's log has the details.`,
    };
  }
  const heading = `${name} did not start`;
  if (queue?.diskInUse) return { heading, copy: diskInUseCopy(queue.diskInUse) };
  if (queue?.failed && queue.exitSignal) {
    return {
      heading,
      copy: `The emulator was ended by ${queue.exitSignal} before this Mac started. Try again; if this keeps happening, this Mac's log has the details.`,
    };
  }
  if (queue?.failed) {
    const exit = queue.exitCode != null ? ` (exit ${queue.exitCode})` : "";
    return {
      heading,
      copy: `The launcher stopped before this Mac started${exit}. Try again; if this keeps happening, this Mac's log has the details.`,
    };
  }
  switch (queue?.reason) {
    case "exclusive":
      return {
        heading,
        copy: `A development test run was still using this computer after ${bound}. Start this Mac again when it has finished.`,
      };
    case "shared-cap":
      return {
        heading,
        copy: `${runningMacs(queue.max)} None shut down within ${bound}. Shut one of them down, then start this Mac again.`,
      };
    // A dead holder's token, often another login's that this account cannot remove: nothing
    // is running, so "shut one down" would be wrong. A restart clears /tmp's tokens.
    case "stale":
      return {
        heading,
        copy: "A Mac that quit unexpectedly is still holding a place on this computer. Try again; if this keeps happening, restart this computer.",
      };
    default:
      return {
        heading,
        copy: `Other Macs were still using this computer after ${bound}. Try again when another Mac has shut down.`,
      };
  }
}

export function transportStatusView(
  state: ConsoleTransportState,
  queue: LaunchQueueState | null | undefined,
  detail?: string,
  nowMs: number = Date.now(),
): TransportStatusView {
  if (state === "connected") {
    return { hidden: true, heading: "", copy: "", keyHints: false, fallbackNotice: false, cancel: false };
  }
  // A queued launch outranks "failed": the connection failed because nothing is listening yet,
  // which is the expected consequence of waiting, not a display fault.
  if (queue?.waiting) {
    const bounded = admissionWaitView(queue, nowMs);
    return {
      hidden: false,
      heading: bounded?.heading ?? LAUNCH_QUEUE_HEADING,
      copy: bounded?.copy ?? launchQueueCopy(queue.purpose),
      keyHints: false,
      fallbackNotice: false,
      cancel: true,
    };
  }
  if (state === "failed") {
    return {
      hidden: false,
      heading: "Interactive display unavailable",
      copy: detail || "Use the native guest window while SheepStation retries.",
      keyHints: false,
      fallbackNotice: true,
      cancel: false,
    };
  }
  return {
    hidden: false,
    heading: "Connecting interactive display…",
    copy: detail || "This Mac is starting. The connection stays on this Mac.",
    keyHints: true,
    fallbackNotice: true,
    cancel: false,
  };
}

import { describe, expect, it, vi } from "vitest";
// Read as text through Vite (see menu-commands.test.ts): no Node types needed.
import mainTs from "../main.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import libraryViewTs from "../library/library-view.ts?raw";
import {
  LAUNCH_QUEUE_HEADING,
  admissionTimeoutView,
  admissionWaitView,
  startCountdown,
  waitRemainingS,
  transportStatusView,
  waitBoundPhrase,
} from "./console-status.ts";

function renderDetailPaneSource(): string {
  const start = libraryViewTs.indexOf("export function renderDetailPane(): string {");
  const end = libraryViewTs.indexOf("\nexport function ", start + 10);
  return libraryViewTs.slice(start, end);
}

describe("queued launch (item 5)", () => {
  it("says the Mac is waiting, not that the display failed", () => {
    for (const state of ["connecting", "failed"] as const) {
      const view = transportStatusView(state, { waiting: true });
      expect(view.heading).toBe(LAUNCH_QUEUE_HEADING);
      expect(view.heading).not.toMatch(/unavailable/i);
      expect(view.fallbackNotice).toBe(false);
      expect(view.keyHints).toBe(false);
    }
  });

  it("names the other run's purpose only when the launcher printed one", () => {
    expect(transportStatusView("failed", { waiting: true, purpose: "golden e2e" }).copy).toContain("golden e2e");
    expect(transportStatusView("failed", { waiting: true, purpose: "  " }).copy).not.toContain("“");
    expect(transportStatusView("failed", { waiting: true, purpose: null }).copy).toMatch(/starts on its own/);
  });

  it("returns to the ordinary copy once the boot proceeds", () => {
    expect(transportStatusView("failed", { waiting: false }).heading).toBe("Interactive display unavailable");
    expect(transportStatusView("connecting", null).heading).toBe("Connecting interactive display…");
    expect(transportStatusView("connected", { waiting: true }).hidden).toBe(true);
  });

  it("listens for the supervisor's launch-queue event and reads it back for a late Console", () => {
    expect(mainTs).toContain('listen("launch-queue"');
    expect(libraryActionsTs).toContain('"get_launch_queue_state"');
    // A stopped Mac's queue state is dropped with its other per-run state.
    expect(libraryActionsTs).toMatch(/store\.guestVmRuntimeStatusByVm\.clear\(id\);\s*store\.launchQueueByVm\.delete\(id\);/);
  });
});

describe("starting hints (item 6)", () => {
  it("never draws a window-wide overlay over the Library", () => {
    expect(mainTs).not.toContain("fullscreen-overlay");
    expect(mainTs).not.toContain("showFullscreenOverlay");
    expect(libraryViewTs).not.toContain("fullscreen-overlay");
    expect(libraryViewTs).not.toContain("showFullscreenOverlay");
  });

  it("shows the key hints only while really starting", () => {
    expect(transportStatusView("connecting", null).keyHints).toBe(true);
    expect(transportStatusView("failed", null).keyHints).toBe(false);
    expect(transportStatusView("connecting", { waiting: true }).keyHints).toBe(false);
  });
});

describe("bounded admission wait (#2979)", () => {
  const capped = { waiting: true, reason: "shared-cap", boundS: 60, max: 3 };

  it("says why it waits and for how long, and offers Cancel", () => {
    const view = transportStatusView("failed", capped);
    expect(view.heading).toBe("Waiting for another Mac to shut down…");
    expect(view.copy).toContain("3 Macs are already running");
    expect(view.copy).toContain("in the next 1 minute");
    expect(view.cancel).toBe(true);
    expect(view.keyHints).toBe(false);
    expect(view.fallbackNotice).toBe(false);
    const exclusive = transportStatusView("connecting", { ...capped, reason: "exclusive" });
    expect(exclusive.heading).toBe("Waiting for a test run on this computer…");
    expect(exclusive.copy).toMatch(/test run is using this computer/);
    expect(transportStatusView("connecting", { ...capped, reason: "stale" }).heading).toMatch(/quit unexpectedly/);
  });

  it("keeps the older copy for an unbounded wait line, and still offers Cancel", () => {
    const view = transportStatusView("connecting", { waiting: true, reason: null });
    expect(view.heading).toBe(LAUNCH_QUEUE_HEADING);
    expect(view.cancel).toBe(true);
  });

  it("never offers Cancel once the Mac is starting or shown", () => {
    expect(transportStatusView("connecting", null).cancel).toBe(false);
    expect(transportStatusView("failed", { waiting: false }).cancel).toBe(false);
    expect(transportStatusView("connected", capped).cancel).toBe(false);
  });

  it("phrases the bound as a person would", () => {
    expect(waitBoundPhrase(60)).toBe("1 minute");
    expect(waitBoundPhrase(120)).toBe("2 minutes");
    expect(waitBoundPhrase(90)).toBe("90 seconds");
  });

  it("names a refused start and what to do, distinct from a plain stop", () => {
    const capView = admissionTimeoutView("Work Mac", { ...capped, waiting: false, timedOut: true });
    expect(capView.heading).toBe("Work Mac did not start");
    expect(capView.copy).toContain("within 1 minute");
    expect(capView.copy).toMatch(/Shut one of them down, then start this Mac again/);
    const exclusive = admissionTimeoutView("Work Mac", { waiting: false, reason: "exclusive", boundS: 60, timedOut: true });
    expect(exclusive.copy).toMatch(/still using this computer after 1 minute/);
    expect(admissionTimeoutView("Work Mac", null).copy).toMatch(/Try again when another Mac has shut down/);
  });

  it("wires Cancel to the dump-safe stop and the refusal to the Library views", () => {
    const cancelCase = libraryActionsTs.slice(
      libraryActionsTs.indexOf('case "cancel-queued-start":'),
      libraryActionsTs.indexOf('case "launch":'),
    );
    expect(cancelCase).toContain('invoke("force_stop_vm", { id })');
    const src = renderDetailPaneSource();
    expect(src).toContain('data-action="cancel-queued-start"');
    expect(libraryActionsTs).toContain("admissionTimeoutView(name, refused)");
    // The supervisor's record is read when a Mac stops, before its per-run state is dropped.
    expect(libraryActionsTs).toMatch(/await noteAdmissionTimeout\(id\);\s*store\.guestVmRuntimeStatusByVm\.clear\(id\);/);
    expect(libraryActionsTs).toContain('"get_launch_admission_timeout"');
    // A new Start clears the refusal so the next stop is judged on its own.
    expect(libraryActionsTs).toMatch(/export async function startMac\(id: string, insertAfterInstall\?: SetupDisc\): Promise<void> \{\s*if \(id\) store\.admissionTimeoutByVm\.delete\(id\);/);
    expect(libraryActionsTs).toMatch(/started: \(id\) => \{\s*store\.admissionTimeoutByVm\.delete\(id\);\s*\},/);
    expect(libraryActionsTs).toMatch(/if \(!refused\) \{\s*store\.admissionTimeoutByVm\.delete\(id\);/);
  });
});

describe("admission countdown and stale refusal (#2979 review)", () => {
  const since = 1_000_000;
  const waiting = { waiting: true, reason: "shared-cap", boundS: 60, max: 3, waitingSinceMs: since };

  it("counts down from the supervisor's start, clamped to 0..bound", () => {
    expect(waitRemainingS(waiting, since)).toBe(60);
    expect(waitRemainingS(waiting, since + 18_000)).toBe(42);
    expect(waitRemainingS(waiting, since + 59_001)).toBe(1);
    expect(waitRemainingS(waiting, since + 90_000)).toBe(0);
    // A clock that steps backwards cannot add time.
    expect(waitRemainingS(waiting, since - 30_000)).toBe(60);
    expect(waitRemainingS({ waiting: true }, since)).toBeNull();
  });

  it("puts the remaining time in the waiting copy", () => {
    expect(admissionWaitView(waiting, since)!.copy).toContain("in the next 1 minute");
    expect(admissionWaitView(waiting, since + 18_000)!.copy).toContain("in the next 42 seconds");
    expect(admissionWaitView(waiting, since + 120_000)!.copy).toContain("in the next few seconds");
    expect(transportStatusView("connecting", waiting, undefined, since + 30_000).copy).toContain("30 seconds");
  });

  it("refreshes once a second until stopped", () => {
    vi.useFakeTimers();
    try {
      let ticks = 0;
      const stop = startCountdown(() => { ticks += 1; });
      vi.advanceTimersByTime(3_000);
      expect(ticks).toBe(3);
      stop();
      vi.advanceTimersByTime(3_000);
      expect(ticks).toBe(3);
    } finally {
      vi.useRealTimers();
    }
  });

  it("says a stale holder blocks, without claiming that Macs are running", () => {
    const stale = { ...waiting, reason: "stale" };
    expect(admissionWaitView(stale, since)!.heading).toMatch(/quit unexpectedly/);
    const refused = admissionTimeoutView("Work Mac", { ...stale, waiting: false, timedOut: true });
    expect(refused.heading).toBe("Work Mac did not start");
    expect(refused.copy).toMatch(/quit unexpectedly is still holding a place/);
    expect(refused.copy).toMatch(/restart this computer/);
    expect(refused.copy).not.toMatch(/running|Shut one/);
  });

  it("disables Cancel after the first click and runs the countdown only while waiting", () => {
    const cancelCase = libraryActionsTs.slice(
      libraryActionsTs.indexOf('case "cancel-queued-start":'),
      libraryActionsTs.indexOf('case "launch":'),
    );
    expect(cancelCase).toMatch(/!\(target as HTMLButtonElement\)\.disabled\)/);
    expect(cancelCase).toMatch(/\(target as HTMLButtonElement\)\.disabled = true;\s*try \{\s*await invoke\("force_stop_vm"/);
    expect(libraryActionsTs).toMatch(/const counting = Boolean\(queue\?\.waiting && queue\.boundS\);/);
    expect(libraryActionsTs).toContain("syncAdmissionCountdown();");
    expect(libraryActionsTs).toContain("waitingSinceMs: queue.waitingSinceMs ?? null");
  });
});

describe("unexpected launcher exit before admission (#2979 third review)", () => {
  it("is a named refusal with the exit status, never the raw launcher line", () => {
    const raw = "ns-boot-lock: ERROR: strict mkdir failed for shared token /private/tmp/x/shared/token0 (status 2); pid=4242";
    const view = admissionTimeoutView("Work Mac", { waiting: false, failed: true, exitCode: 2, lastLine: raw });
    expect(view.heading).toBe("Work Mac did not start");
    expect(view.copy).toContain("(exit 2)");
    expect(view.copy).toMatch(/log has the details/);
    // This copy is also the Library banner: no launcher text, paths or pids.
    expect(view.copy).not.toContain("ns-boot-lock");
    expect(view.copy).not.toContain("/private/tmp");
    expect(view.copy).not.toMatch(/pid=/);
  });
});

describe("a disk that something else is using", () => {
  const copyFor = (diskInUse: string) => {
    const view = admissionTimeoutView("Work Mac", {
      waiting: false, failed: true, exitCode: 70, diskInUse, lastLine: "vncport = 5901",
    });
    expect(view.heading).toBe("Work Mac did not start");
    // The cause is known, so the general advice and the raw last line stay out.
    expect(view.copy).not.toMatch(/log has the details|exit 70|vncport/);
    expect(view.copy).toMatch(/^[^.]+ disks\b[^.]*\. [^.]+, then start this Mac again\.$/);
    return view.copy;
  };

  it("names another Mac, or macOS, when the engine could tell", () => {
    // It can be this Mac's own last run: do not send anyone looking for a Mac that is not there.
    expect(copyFor("mac")).toContain("another Mac in SheepStation, or by an earlier run of this Mac");
    expect(copyFor("mac")).toContain("Shut that Mac down or wait for it to close");
    // An image attached without a volume is not in the Finder.
    expect(copyFor("macos")).toContain("in use by macOS. Eject the disk in the Finder, or in Disk Utility");
    expect(copyFor("self")).toContain("both of its disks. Remove one of the two");
  });

  it("says another program, and does not guess, when it could not", () => {
    for (const holder of ["unknown", "a-later-word"]) {
      const copy = copyFor(holder);
      expect(copy).toContain("in use by another program");
      expect(copy).not.toMatch(/another Mac|macOS|Finder/);
    }
  });
});

describe("engine ended by a signal before admission", () => {
  it("names the signal instead of saying nothing about the cause", () => {
    const view = admissionTimeoutView("Work Mac", {
      waiting: false,
      failed: true,
      exitCode: null,
      exitSignal: "signal 9 (SIGKILL)",
      lastLine: "/private/tmp/x pid=4242",
    });
    expect(view.heading).toBe("Work Mac did not start");
    expect(view.copy).toContain("The emulator was ended by signal 9 (SIGKILL) before this Mac started.");
    expect(view.copy).toMatch(/log has the details/);
    expect(view.copy).not.toContain("/private/tmp");
  });
});

describe("post-admission fail-closed exit 70 (#3512)", () => {
  it("names a failed same-PID restart cleanly without raw paths or pids", () => {
    const raw = "[RESTART] FATAL: NewWorld producers failed to restart pid=9182 /private/tmp/x";
    const view = admissionTimeoutView("Work Mac", {
      waiting: false,
      runtimeFailed: true,
      restartFailed: true,
      exitCode: 70,
      lastLine: raw,
    });
    expect(view.heading).toBe("Work Mac could not restart");
    expect(view.copy).toContain("(exit 70)");
    expect(view.copy).toMatch(/Start this Mac again/);
    expect(view.copy).not.toContain("StartRuntime");
    expect(view.copy).not.toContain("/private/tmp");
    expect(view.copy).not.toMatch(/pid=/);
  });

  it("distinguishes non-restart exit 70 from pre-admission startup failures", () => {
    const view = admissionTimeoutView("Work Mac", {
      waiting: false,
      runtimeFailed: true,
      restartFailed: false,
      exitCode: 70,
      lastLine: "fatal host remap failure",
    });
    expect(view.heading).toBe("Work Mac stopped with a software error");
    expect(view.copy).toContain("(exit 70)");
    expect(view.heading).not.toContain("did not start");
  });
});

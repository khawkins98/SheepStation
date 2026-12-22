import { afterEach, beforeAll, beforeEach, describe, expect, it, vi } from "vitest";
// Read as text through Vite (see console-status.test.ts): no Node types needed.
import libraryActionsTs from "../library/library-actions.ts?raw";
import libraryViewTs from "../library/library-view.ts?raw";
import appStoreTs from "../state/app-store.ts?raw";
import rustWatch from "../../src-tauri/src/shutdown_watch.rs?raw";
import {
  FORCE_STOP_NOTE,
  GENERIC_STALL_COPY,
  SOFTWARE_UPDATE_COPY,
  ShutdownStallTracker,
  renderShutdownStallNotice,
  shutdownStallView,
  type ShutdownWatchView,
} from "./shutdown-stall.ts";

const STALL_MS = 60_000;

beforeAll(() => {
  // The shared escaper delegates to a text node; same stub as initialize-notice.test.ts.
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;");
        },
      };
    },
  });
});

function watch(cause: string, requestedAtMs = Date.now()): ShutdownWatchView {
  return { requestedAtMs, stallAfterMs: STALL_MS, dialogCleared: true, cause };
}

describe("stalled Shut Down (#3013)", () => {
  beforeEach(() => {
    vi.useFakeTimers();
    vi.setSystemTime(new Date("2026-11-17T20:00:00Z"));
  });
  afterEach(() => vi.useRealTimers());

  it("shows nothing for a healthy 3 s Shut Down, even with the Engine seen", () => {
    const tracker = new ShutdownStallTracker();
    const w = watch("software-update");
    expect(tracker.update("m", "My Mac", w, Date.now())).toBe(false);
    vi.advanceTimersByTime(3_000);
    expect(tracker.view("m", "My Mac", Date.now()).kind).toBe("none");
    // The Mac powered off: the supervisor has no run, so the reply is null.
    expect(tracker.update("m", "My Mac", null, Date.now())).toBe(false);
    expect(renderShutdownStallNotice("m", tracker.view("m", "My Mac", Date.now()))).toBe("");
  });

  it("stays quiet until the bound, then names Software Update when the Engine was seen", () => {
    const tracker = new ShutdownStallTracker();
    const w = watch("software-update");
    tracker.update("m", "My Mac", w, Date.now());
    vi.advanceTimersByTime(STALL_MS - 1);
    expect(tracker.update("m", "My Mac", w, Date.now())).toBe(false);
    vi.advanceTimersByTime(1);
    // Same reply, new answer: the window must re-render on the bound alone.
    expect(tracker.update("m", "My Mac", w, Date.now())).toBe(true);
    const view = tracker.view("m", "My Mac", Date.now());
    expect(view.kind).toBe("software-update");
    expect(view.heading).toBe("My Mac is still running");
    expect(view.copy).toBe(SOFTWARE_UPDATE_COPY);
    expect(view.copy).toContain("Control Panels > Software Update");
    expect(tracker.update("m", "My Mac", w, Date.now())).toBe(false);
  });

  it("can reopen the Mac to check a warning without offering an early force stop", () => {
    const w = { ...watch("unknown", 0), dialogCleared: true, checkNetworkTime: true };
    const tracker = new ShutdownStallTracker();
    expect(tracker.update("m", "Mac", w, 21000)).toBe(true);
    const html = renderShutdownStallNotice("m", tracker.view("m", "Mac", 21000), "library");
    expect(html).toContain("If you see a yellow Network Time Error");
    expect(html).toContain('data-action="show-vm"');
    expect(html).not.toContain("Force Stop");
    expect(tracker.update("m", "Mac", w, STALL_MS)).toBe(true);
    expect(tracker.view("m", "Mac", STALL_MS).forceStopNote).toBe(FORCE_STOP_NOTE);
    expect(shutdownStallView("Mac", { ...w, dialogCleared: false }, 21000).kind).toBe("none");
    expect(shutdownStallView("Mac", { ...w, cause: "software-update" }, STALL_MS).kind).toBe("software-update");
  });

  it("uses the generic copy when the Engine was not seen running", () => {
    vi.advanceTimersByTime(0);
    const view = shutdownStallView("My Mac", watch("unknown", Date.now() - STALL_MS), Date.now());
    expect(view.kind).toBe("generic");
    expect(view.copy).toBe(GENERIC_STALL_COPY);
    expect(view.copy).not.toMatch(/software update/i);
    expect(view.copy).toContain("Special > Shut Down");
  });

  it("offers Force Stop only through the existing confirmation, with what it costs", () => {
    const html = renderShutdownStallNotice("m", shutdownStallView("My Mac", watch("unknown", 0), STALL_MS));
    expect(html).toContain('data-action="force-stop"');
    expect(html).toContain('data-id="m"');
    expect(html).toContain("not shut down cleanly");
    expect(FORCE_STOP_NOTE).toMatch(/Anything not yet saved/);
    // The "force-stop" action opens the confirmation modal before force_stop_vm.
    const forceStart = libraryActionsTs.indexOf('case "force-stop": {');
    expect(forceStart).toBeGreaterThan(-1);
    const forceEnd = libraryActionsTs.indexOf("\n      case ", forceStart + 1);
    const forceCase = libraryActionsTs.slice(forceStart, forceEnd);
    expect(forceCase).toContain('invoke("force_stop_vm", { id })');
    expect(forceCase).not.toContain('"stop_vm"');
    expect(forceCase.indexOf("openModal")).toBeGreaterThan(-1);
    expect(forceCase.indexOf("openModal")).toBeLessThan(forceCase.indexOf('invoke("force_stop_vm"'));
    expect(libraryActionsTs).not.toContain('"stop_vm"');
  });

  it("never stops the Mac itself", () => {
    const tracker = new ShutdownStallTracker();
    tracker.update("m", "My Mac", watch("software-update"), Date.now());
    vi.advanceTimersByTime(10 * 60_000);
    tracker.update("m", "My Mac", watch("software-update", Date.now() - 10 * 60_000), Date.now());
    expect(vi.getTimerCount()).toBe(0);
    // The helpers that the poll and render call contain no stop path.
    const helpers = libraryViewTs.slice(
      libraryViewTs.indexOf("export function shutdownStallNoticeFor"),
      libraryViewTs.indexOf("export async function refreshShutdownWatch"),
    );
    const refresh = libraryViewTs.slice(
      libraryViewTs.indexOf("export async function refreshShutdownWatch"),
      libraryViewTs.indexOf("export async function refreshShutdownWatch") + 600,
    );
    for (const src of [appStoreTs.slice(appStoreTs.indexOf("shutdownStalls ="), appStoreTs.indexOf("shutdownStalls =") + 100), helpers, refresh]) {
      expect(src).not.toMatch(/stop_vm|force_stop_vm|SIGTERM/);
    }
  });

  it("carries no paths, pids or log text in any copy", () => {
    for (const cause of ["software-update", "unknown"]) {
      const view = shutdownStallView("My Mac", watch(cause, 0), STALL_MS);
      const html = renderShutdownStallNotice("m", view, "library") + renderShutdownStallNotice("m", view, "console");
      const text = `${view.heading} ${view.copy} ${view.forceStopNote}`;
      expect(text).not.toMatch(/\/Users|\/tmp|\bpid\b|\[APP\]|\[BOOT\]|POWER-RECEIPT|\.log\b|\.dsk\b/);
      expect(html).toContain("role=\"status\"");
    }
  });

  it("forgets a stopped Mac, and the Library notice is the amber warning, not an error", () => {
    const tracker = new ShutdownStallTracker();
    tracker.update("m", "My Mac", watch("software-update", 0), STALL_MS);
    expect(tracker.view("m", "My Mac", STALL_MS).kind).toBe("software-update");
    tracker.clear("m");
    expect(tracker.view("m", "My Mac", STALL_MS).kind).toBe("none");
    const lib = renderShutdownStallNotice("m", shutdownStallView("My Mac", watch("unknown", 0), STALL_MS), "library");
    expect(lib).toContain("engine-warning");
  });

  it("is wired: polled for the front Mac, cleared on stop, shown in Console and Library", () => {
    expect(libraryViewTs).toContain('"get_shutdown_watch"');
    expect(libraryActionsTs).toMatch(/const statusVmId = store\.selectedVmId;\s*if \(statusVmId && newRunning\.has\(statusVmId\)\)/);
    expect(libraryActionsTs).toMatch(/const stallChanged = await refreshShutdownWatch\(statusVmId\);/);
    expect(libraryActionsTs).toMatch(/store\.launchQueueByVm\.delete\(id\);\s*store\.shutdownStalls\.clear\(id\);/);
    expect(libraryViewTs).toContain('shutdownStallNoticeFor(selected.id, selected.name, "library")');
  });

  it("matches the supervisor's bound and cause names", () => {
    expect(rustWatch).toMatch(/pub const STALL_AFTER_MS: u64 = 60_000;/);
    expect(rustWatch).toContain('"software-update"');
  });
});

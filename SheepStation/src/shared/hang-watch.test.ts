import { beforeAll, describe, expect, it, vi } from "vitest";
import libraryActionsTs from "../library/library-actions.ts?raw";
import consoleControllerTs from "../sdl3-console/console-controller.ts?raw";
import {
  HANG_WATCH_COPY,
  HANG_WATCH_HEADING,
  HangWatchTracker,
  renderHangWatchNotice,
} from "./hang-watch.ts";
import { FORCE_STOP_NOTE } from "./shutdown-stall.ts";

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

describe("masked-DEC hang watchdog banner", () => {
  it("shows on hanging=true and auto-dismisses on recovery", () => {
    const tracker = new HangWatchTracker();
    expect(tracker.view("mac-1").visible).toBe(false);
    expect(renderHangWatchNotice("mac-1", tracker.view("mac-1"))).toBe("");

    expect(tracker.setHangState("mac-1", true, "masked_dec_10s")).toBe(true);
    const view = tracker.view("mac-1");
    expect(view.visible).toBe(true);
    expect(view.heading).toBe(HANG_WATCH_HEADING);
    expect(view.copy).toBe(HANG_WATCH_COPY);
    expect(view.forceStopNote).toBe(FORCE_STOP_NOTE);

    // Re-emitting true while visible does not re-trigger change.
    expect(tracker.setHangState("mac-1", true, "masked_dec_10s")).toBe(false);

    // Recovery auto-dismisses.
    expect(tracker.setHangState("mac-1", false, "masked_dec_10s")).toBe(true);
    expect(tracker.view("mac-1").visible).toBe(false);
  });

  it("Wait suppresses only the current episode until cleared and re-asserted", () => {
    const tracker = new HangWatchTracker();
    expect(tracker.setHangState("mac-1", true, "masked_dec_10s")).toBe(true);
    expect(tracker.dismissForWait("mac-1")).toBe(true);
    expect(tracker.view("mac-1").visible).toBe(false);

    // Duplicate true in the same episode stays dismissed.
    expect(tracker.setHangState("mac-1", true, "masked_dec_10s")).toBe(false);
    expect(tracker.view("mac-1").visible).toBe(false);

    // Recovery resets episode; a later hang re-appears.
    expect(tracker.setHangState("mac-1", false)).toBe(false);
    expect(tracker.setHangState("mac-1", true, "masked_dec_10s")).toBe(true);
    expect(tracker.view("mac-1").visible).toBe(true);
  });

  it("clears when sleeping or when the Mac exits", () => {
    const tracker = new HangWatchTracker();
    tracker.setHangState("mac-1", true, "masked_dec_10s");
    expect(tracker.setSleeping("mac-1", false)).toBe(false);
    expect(tracker.view("mac-1").visible).toBe(true);
    expect(tracker.setSleeping("mac-1", true)).toBe(true);
    expect(tracker.view("mac-1").visible).toBe(false);

    tracker.setHangState("mac-1", true, "masked_dec_10s");
    expect(tracker.clear("mac-1")).toBe(true);
    expect(tracker.view("mac-1").visible).toBe(false);
  });

  it("renders Wait, Restart, and Force Stop via existing FORCE_STOP_NOTE without VM wording or em dashes", () => {
    const tracker = new HangWatchTracker();
    tracker.setHangState("mac-1", true, "masked_dec_10s");
    const html = renderHangWatchNotice("mac-1", tracker.view("mac-1", true), "library");
    expect(html).toContain(HANG_WATCH_HEADING);
    expect(html).toContain('data-action="hang-wait"');
    expect(html).toContain('data-action="restart"');
    expect(html).toContain('data-action="force-stop"');
    expect(html).toContain(FORCE_STOP_NOTE);
    expect(html).not.toMatch(/\bVMs?\b/);
    expect(html).not.toContain("—");

    const noRestart = renderHangWatchNotice("mac-1", tracker.view("mac-1", false), "library");
    expect(noRestart).not.toContain('data-action="restart"');
  });

  it("is wired into console event stream, sleep, restart, and stop lifecycle", () => {
    expect(consoleControllerTs).toContain('case "hang_state":');
    expect(libraryActionsTs).toContain('case "hang-wait":');
    expect(libraryActionsTs).toContain("hangWatches.clear(id)");
    expect(consoleControllerTs).toContain("hangWatches.setSleeping(");
  });
});

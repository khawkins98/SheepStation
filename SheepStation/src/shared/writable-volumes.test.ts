import { describe, expect, it } from "vitest";
import mainTs from "../main.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import mediaModalsTs from "../library/media-modals.ts?raw";
import consoleControllerTs from "../sdl3-console/console-controller.ts?raw";
import macSettingsTs from "../settings-window/mac-settings.ts?raw";
import wizardViewTs from "../wizard/wizard-view.ts?raw";
import {
  disksNotDuplicated,
  activeWritableCount,
  formatVolumeSize,
  needsWritablePersistencePrompt,
  strandedVolumeMessage,
  volumeIsStranded,
  volumesNeedRestartNote,
  VOLUME_STRANDED_AFTER_MS,
  libraryWritableAvailability,
  volumeActionControls,
  volumeActionToast,
  volumeHostAccessLabel,
  volumeKindLabel,
  volumeRowSummary,
  volumeStateLabel,
  volumeWhere,
  workDiskCreationToast,
  type VolumeActionResult,
  type WritableVolumeView,
} from "./writable-volumes.ts";

function volume(overrides: Partial<WritableVolumeView> = {}): WritableVolumeView {
  return {
    path: "/vm/volumes/work.dsk",
    kind: "work-disk",
    label: "Work Disk",
    readOnly: false,
    attachAtStart: true,
    handedOver: false,
    handoverDir: null,
    bytes: 250 * 1024 * 1024,
    present: true,
    mountState: "mounted",
    hostWindow: false,
    drive: 3,
    volumeName: "Work Disk",
    ...overrides,
  };
}

function result(overrides: Partial<VolumeActionResult> = {}): VolumeActionResult {
  return {
    ok: true,
    outcome: "ok",
    busy: false,
    message: "",
    path: "/vm/volumes/work.dsk",
    drive: 3,
    osErr: 0,
    wasMounted: true,
    blocks: 512000,
    volumeName: "Work Disk",
    elapsedMs: 24,
    ...overrides,
  };
}

const RUNNING = { running: true, measured: true };
const STOPPED = { running: false, measured: false };
/** The Mac is up but the emulator has not answered VOLUME_LIST yet. */
const UNMEASURED = { running: true, measured: false };

describe("where a disk is", () => {
  it("reports a mounted volume as on the Mac", () => {
    expect(volumeWhere(volume(), RUNNING)).toBe("mac");
    expect(volumeStateLabel(volume(), RUNNING)).toBe("on the Mac");
  });

  it("never says mounted merely because the volume was attached", () => {
    const attachedNotMounted = volume({ present: true, mountState: "not-mounted" });
    expect(volumeWhere(attachedNotMounted, RUNNING)).toBe("arriving");
    expect(volumeStateLabel(attachedNotMounted, RUNNING)).toBe("waiting for Mac OS");
  });

  it("keeps cannot-measure distinct from a measured not-mounted", () => {
    const cannotMeasure = volume({ present: true, mountState: "cannot-measure" });
    const notMounted = volume({ present: true, mountState: "not-mounted" });
    expect(volumeWhere(cannotMeasure, RUNNING)).toBe("unknown");
    expect(volumeWhere(notMounted, RUNNING)).toBe("arriving");
    expect(volumeStateLabel(cannotMeasure, RUNNING)).not.toBe(
      volumeStateLabel(notMounted, RUNNING),
    );
    expect(volumeStateLabel(cannotMeasure, RUNNING)).toBe("state unknown");
  });

  it("does not turn an unanswered list into a measured absence", () => {
    expect(volumeWhere(volume({ present: false }), UNMEASURED)).toBe("unknown");
    expect(volumeStateLabel(volume({ present: false }), UNMEASURED)).toBe("state unknown");
  });

  it("says a stopped Mac's disk is ready at next start, not missing", () => {
    expect(volumeWhere(volume({ present: false }), STOPPED)).toBe("off");
    expect(volumeStateLabel(volume({ present: false }), STOPPED)).toBe("ready at next start");
  });

  it("puts a handed-over disk on this computer and nowhere else", () => {
    const handed = volume({ handedOver: true, handoverDir: "/vm/handover/work", present: false });
    expect(volumeWhere(handed, RUNNING)).toBe("host");
    expect(volumeStateLabel(handed, RUNNING)).toBe("on this computer");
    expect(volumeHostAccessLabel(handed, RUNNING)).toBe("yours until you put it back");
  });
});

describe("what the host may do", () => {
  it("states the host's access on every row", () => {
    expect(volumeHostAccessLabel(volume(), RUNNING)).toBe("drop files here any time");
    expect(volumeHostAccessLabel(volume({ readOnly: true }), RUNNING)).toBe("read-only on the Mac");
  });

  it("summarises a row with size, kind, state and host access", () => {
    const summary = volumeRowSummary(volume(), RUNNING);
    expect(summary).toBe("250 MB · work disk · on the Mac · drop files here any time");
  });

  it("labels a writable library copy as a disc", () => {
    const title = volume({ kind: "library", label: "Marathon", bytes: 60 * 1024 * 1024 });
    expect(volumeRowSummary(title, RUNNING)).toContain("disc · writable copy");
    const readOnlySession = volume({
      kind: "library",
      readOnly: true,
      sessionOnly: true,
      mountState: "mounted",
      label: "Classic Software",
      bytes: 64 * 1024 * 1024,
    });
    expect(volumeKindLabel(readOnlySession)).toBe("disc");
    expect(volumeRowSummary(readOnlySession, RUNNING)).toBe(
      "64 MB · disc · on the Mac · read-only · this session only",
    );
  });

  it("formats sizes in the units the disks pane uses", () => {
    expect(formatVolumeSize(250 * 1024 * 1024)).toBe("250 MB");
    expect(formatVolumeSize(2 * 1024 ** 3)).toBe("2.0 GB");
    expect(formatVolumeSize(0)).toBe("");
  });
});

describe("which controls a row offers", () => {
  it("offers a drop and a hand-over while the disk is on the Mac", () => {
    const controls = volumeActionControls(volume(), RUNNING);
    expect(controls.canDropFiles).toBe(true);
    expect(controls.canHandOver).toBe(true);
    expect(controls.canPutBack).toBe(false);
    expect(controls.canDetach).toBe(true);
  });

  it("offers only put back while the disk is handed over", () => {
    const controls = volumeActionControls(volume({ handedOver: true }), RUNNING);
    expect(controls).toEqual({
      canDropFiles: false,
      canHandOver: false,
      canPutBack: true,
      canDetach: false,
      canAttach: false,
      canRetryPutBack: false,
      canDiscardRetained: false,
      canRemove: false,
    });
  });

  it("refuses a drop on a read-only title", () => {
    expect(volumeActionControls(volume({ readOnly: true }), RUNNING).canDropFiles).toBe(false);
  });

  it("allows a drop with the Mac stopped -- there is no guest to refuse it", () => {
    expect(volumeActionControls(volume({ present: false }), STOPPED).canDropFiles).toBe(true);
  });

  it("refuses a drop while the disk has not reached Mac OS yet", () => {
    const arriving = volume({ present: true, mountState: "not-mounted" });
    expect(volumeActionControls(arriving, RUNNING).canDropFiles).toBe(false);
  });

  it("keeps a refused artifact separate from ownership and offers only its retry", () => {
    const retained = volume({ retainedHandoverDir: "/tmp/saved", handedOver: false });
    const controls = volumeActionControls(retained, RUNNING);
    expect(volumeWhere(retained, RUNNING)).toBe("mac");
    expect(volumeHostAccessLabel(retained, RUNNING)).toContain("saved host changes");
    expect(controls.canRetryPutBack).toBe(true);
    expect(controls.canHandOver).toBe(false);
    expect(controls.canDropFiles).toBe(false);
    expect(controls.canRemove).toBe(false);
    expect(controls.canDiscardRetained).toBe(true);
    expect(volumeActionControls(retained, STOPPED).canRetryPutBack).toBe(true);
  });
});

describe("how an outcome is announced", () => {
  it("presents refused-busy as an ordinary message, not an error", () => {
    const busy = volumeActionToast(
      result({
        ok: false,
        busy: true,
        outcome: "refused-busy",
        osErr: -47,
        message:
          "Mac OS is using a file on this disk, so it cannot be handed to the host right now. Close the file or quit the application, then try again.",
      }),
    );
    expect(busy.tone).toBe("info");
    expect(busy.message).toContain("Close the file");
    expect(busy.durationMs).toBeGreaterThan(6000);
  });

  it("still says something when a busy refusal arrives with no sentence", () => {
    const busy = volumeActionToast(result({ ok: false, busy: true, outcome: "refused-busy" }));
    expect(busy.tone).toBe("info");
    expect(busy.message).toContain("Quit the application");
  });

  it("acknowledges a created Work Disk when live attachment needs the driver", () => {
    const refusal = result({
      ok: false,
      outcome: "driver-not-installed",
      message: "Mac OS is not ready for a new disk yet. Wait for the desktop, then try again.",
    });
    expect(workDiskCreationToast(refusal, "Work Disk", {
      running: true, armedAtLaunch: false,
    })).toMatchObject({ tone: "info", message: '"Work Disk" was created. Shut this Mac down, then start it up again to use it.' });
    expect(workDiskCreationToast(refusal, "Work Disk", {
      running: true, armedAtLaunch: true,
    })).toMatchObject({ tone: "info", message: '"Work Disk" was created. Check Drive 2 for its connection status.' });
    expect(workDiskCreationToast(result({ ok: false, outcome: "open-failed" }), "Work Disk", null).tone)
      .toBe("error");
  });

  it("reports a real failure as an error", () => {
    const failed = volumeActionToast(
      result({ ok: false, outcome: "open-failed", message: "The disk image could not be opened." }),
    );
    expect(failed.tone).toBe("error");
    expect(failed.message).toBe("The disk image could not be opened.");
  });

  it("passes a timeout's own wording through rather than blaming the disk", () => {
    const timedOut = volumeActionToast(
      result({
        ok: false,
        outcome: "timeout",
        message: "Mac OS did not respond in time. The disk action may still be in progress. Wait for the Mac to respond and check the disk before trying again.",
      }),
    );
    expect(timedOut.message).toContain("did not respond in time");
    expect(timedOut.message).toContain("may still be in progress");
    expect(timedOut.message).not.toContain("left as it was");
  });

  it("treats an idempotent already as success", () => {
    expect(volumeActionToast(result({ outcome: "already", message: "" })).tone).toBe("success");
  });
});

describe("the library's writable choice", () => {
  it("offers writable when this Mac supports it", () => {
    const availability = libraryWritableAvailability({ supported: true, reason: null });
    expect(availability.available).toBe(true);
    expect(availability.note).toContain("saves");
  });

  it("explains itself with the backend's own reason when it does not", () => {
    const availability = libraryWritableAvailability({
      supported: false,
      reason: "Finish installing Mac OS on this Mac before adding a Work Disk.",
    });
    expect(availability.available).toBe(false);
    expect(availability.note).toBe("Finish installing Mac OS on this Mac before adding a Work Disk.");
  });
});

describe("a Mac started before its disks existed", () => {
  const workDisk = volume({ present: false, mountState: "not-mounted" });

  it("asks for a shutdown and a new start, because Restart keeps the launch environment", () => {
    const note = volumesNeedRestartNote({
      running: true,
      armedAtLaunch: false,
      volumes: [workDisk],
    });
    expect(note).toContain("Shut this Mac down, then start it up again");
    expect(note).toContain("Restart is not enough");
  });

  it("says nothing when the Mac was launched with its disks armed", () => {
    expect(
      volumesNeedRestartNote({ running: true, armedAtLaunch: true, volumes: [workDisk] }),
    ).toBeNull();
  });

  it("says nothing about a stopped Mac, which will be armed at its next start", () => {
    expect(
      volumesNeedRestartNote({ running: false, armedAtLaunch: false, volumes: [workDisk] }),
    ).toBeNull();
  });

  it("says nothing when there are no disks to reach", () => {
    expect(
      volumesNeedRestartNote({ running: true, armedAtLaunch: false, volumes: [] }),
    ).toBeNull();
  });
});

describe("a disk Mac OS took onto a drive and never mounted", () => {
  const now = 1_000_000;
  const longAgo = now - VOLUME_STRANDED_AFTER_MS - 1;
  const halfPresent = volume({ present: true, mountState: "not-mounted" });

  it("is stranded once it has sat unmounted past the deadline", () => {
    expect(volumeIsStranded(halfPresent, RUNNING, longAgo, now)).toBe(true);
  });

  it("is not stranded while it still has time to arrive", () => {
    expect(volumeIsStranded(halfPresent, RUNNING, now - 1000, now)).toBe(false);
  });

  /**
   * The three-valued mount state, load-bearing again. `cannot-measure` means the VCB
   * queue head could not be read -- disconnecting a working disk because we could not
   * see it would be a worse bug than the one this guards against.
   */
  it("never strands a volume whose mount state could not be measured", () => {
    const unreadable = volume({ present: true, mountState: "cannot-measure" });
    expect(volumeIsStranded(unreadable, RUNNING, longAgo, now)).toBe(false);
  });

  it("never strands a mounted volume, a handed-over one, or an absent one", () => {
    expect(volumeIsStranded(volume(), RUNNING, longAgo, now)).toBe(false);
    expect(
      volumeIsStranded(volume({ handedOver: true, present: true, mountState: "not-mounted" }),
        RUNNING, longAgo, now),
    ).toBe(false);
    expect(
      volumeIsStranded(volume({ present: false, mountState: "not-mounted" }), RUNNING, longAgo, now),
    ).toBe(false);
  });

  it("measures nothing when the Mac is stopped or the list went unanswered", () => {
    expect(volumeIsStranded(halfPresent, STOPPED, longAgo, now)).toBe(false);
    expect(volumeIsStranded(halfPresent, UNMEASURED, longAgo, now)).toBe(false);
  });

  it("tells the user what happened and what to do about it", () => {
    const recovered = strandedVolumeMessage("Work Disk", true);
    expect(recovered).toContain("disconnected");
    expect(recovered).toContain("Try connecting it again");
    const stuck = strandedVolumeMessage("Work Disk", false);
    expect(stuck).toContain("Restart this Mac");
  });
});

describe("Console Work Disk status & S4 copy wiring (#3514)", () => {
  it("routes Console Work Disk status through volumeStateLabel instead of raw present", () => {
    const fnStart = mediaModalsTs.indexOf("export function workDiskStatusText(");
    expect(fnStart).toBeGreaterThan(-1);
    const fnEnd = mediaModalsTs.indexOf("\nexport function ", fnStart + 1);
    const fnBody = mediaModalsTs.slice(fnStart, fnEnd);
    expect(fnBody).toContain("volumeStateLabel(");
    expect(consoleControllerTs).toContain('data-device="work-disk"');
    expect(consoleControllerTs).toContain("workDiskStatusText(vm, isRunning)");
    expect(consoleControllerTs).not.toContain('workDiskVolume(vm.id)?.present ? "On this Mac" : "Not attached"');
  });

  it("uses releaseChord, Mac Settings routes, discLabelFor summary, and fixed Removable Disk grammar", () => {
    const allSources = `${mainTs}\n${libraryActionsTs}\n${mediaModalsTs}\n${consoleControllerTs}\n${macSettingsTs}\n${wizardViewTs}`;
    expect(allSources).not.toContain("Ctrl-F5");
    expect(allSources).not.toContain("Configure → Display");
    expect(allSources).not.toContain("Create an Removable Disk?");
    expect(libraryActionsTs).toContain("releaseChord(hotkeyPref)");
    expect(wizardViewTs).toContain("Mac Settings → Display");
    expect(libraryActionsTs).toContain("Create a Removable Disk?");
    expect(macSettingsTs).toContain("hardwareSummary(vm, section, discLabelFor)");
  });
});

describe("#1009 §4.2 writable persistence prompt & session-only controls", () => {
  it("counts only present non-handed-over active volumes excluding incomingPath", () => {
    const work = volume({ path: "/vm/volumes/work.dsk", present: true, handedOver: false });
    const handed = volume({ path: "/vm/volumes/handed.dsk", present: true, handedOver: true });
    const detached = volume({ path: "/vm/volumes/detached.dsk", present: false, handedOver: false });
    const extra = volume({ path: "/vm/volumes/extra.dsk", kind: "local", present: true, handedOver: false });

    expect(activeWritableCount([handed, detached], "/vm/volumes/new.dsk")).toBe(0);
    expect(activeWritableCount([work, handed, detached], "/vm/volumes/new.dsk")).toBe(1);
    expect(activeWritableCount([work], "/vm/volumes/work.dsk")).toBe(0);
    expect(activeWritableCount([work, extra], "/vm/volumes/extra.dsk")).toBe(1);
  });

  it("triggers the session/remember prompt only while running with >= 1 other active volume", () => {
    const work = volume({ path: "/vm/volumes/work.dsk", present: true, handedOver: false });
    expect(needsWritablePersistencePrompt({ running: false, volumes: [work] }, "/vm/volumes/lib2.dsk")).toBe(false);
    expect(needsWritablePersistencePrompt({ running: true, volumes: [] }, "/vm/volumes/lib2.dsk")).toBe(false);
    expect(needsWritablePersistencePrompt({ running: true, volumes: [work] }, "/vm/volumes/work.dsk")).toBe(false);
    expect(needsWritablePersistencePrompt({ running: true, volumes: [work] }, "/vm/volumes/lib2.dsk")).toBe(true);
  });

  it("disallows host handover and labels session-only local disks cleanly", () => {
    const sess = volume({
      path: "/vm/volumes/lib2.dsk",
      kind: "local",
      label: "LibDisk2",
      sessionOnly: true,
      attachAtStart: false,
    });
    expect(volumeKindLabel(sess)).toBe("writable disk");
    expect(volumeHostAccessLabel(sess, RUNNING)).toBe("this session only");
    expect(volumeActionControls(sess, RUNNING).canHandOver).toBe(false);
  });
});

describe("disksNotDuplicated", () => {
  it("names only the disks the copy lacks, and ignores session-only ones", () => {
    const work = { label: "Work Disk" };
    expect(disksNotDuplicated([work], [work])).toBe("");
    expect(disksNotDuplicated([work, { label: "Trial", session_only: true }], [work])).toBe("");
    expect(disksNotDuplicated([work, work], [work])).toContain("“Work Disk”");
    expect(disksNotDuplicated([work, { label: "Games" }], [work])).toMatch(/does not include “Games”:/);
  });
});

it("says files can be added exactly when Add Files… is available", () => {
  for (const status of [RUNNING, { running: false, measured: false }, { running: true, measured: false }]) {
    for (const present of [true, false]) {
      const disk = volume({ present });
      expect(volumeHostAccessLabel(disk, status) === "drop files here any time")
        .toBe(volumeActionControls(disk, status).canDropFiles);
    }
  }
});

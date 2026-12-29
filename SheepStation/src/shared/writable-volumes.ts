/**
 * How a writable volume reads on screen (#1012).
 *
 * The backend returns facts and never a phrase; this file turns them into the row the
 * Disks & CDs pane shows and the sentence a user gets when an action does not go
 * through. Kept out of main.ts so both can be unit tested without a VM, a guest, or a
 * running emulator -- which matters most for the two cases that are easy to get subtly
 * wrong and impossible to reproduce on demand:
 *
 * 1. **Attaching is not mounting.** `mountState` is the guest's own answer and is
 *    THREE-VALUED: `cannot-measure` means the VCB queue head could not be read, which
 *    is not a measured `not-mounted`. Nothing here may collapse the two, and no row may
 *    say "mounted" because an attach succeeded.
 * 2. **`refused-busy` is ordinary.** The Finder's Desktop Manager writes to these
 *    volumes constantly, so a refusal arrives at moments the user cannot predict. It
 *    gets a plain sentence at the moment they asked for the disk -- never an error
 *    styling, never a silent no-op, never a retry that forces it.
 */
import type { WritableVolume } from "./ipc-types.ts";

export type MountState = "mounted" | "not-mounted" | "cannot-measure" | "unknown";

export type VolumeKind = "work-disk" | "library";

export interface WritableVolumeView {
  path: string;
  kind: string;
  label: string;
  readOnly: boolean;
  attachAtStart: boolean;
  handedOver: boolean;
  handoverDir?: string | null;
  retainedHandoverDir?: string | null;
  bytes: number;
  present: boolean;
  mountState: MountState | string;
  hostWindow: boolean;
  drive: number;
  volumeName: string;
  sessionOnly?: boolean;
}

export interface WritableVolumesStatus {
  supported: boolean;
  reason?: string | null;
  running: boolean;
  /** The emulator answered VOLUME_LIST. False is "not measured", never "not mounted". */
  measured: boolean;
  driverOpen: boolean;
  /** Reported for the Inspector only. Measured -96 on one profile and -95 on another. */
  refnum: number;
  windowRefusals: number;
  /** This Mac was launched with its .Disk driver armed. */
  armedAtLaunch: boolean;
  hasWorkDisk: boolean;
  /** The sizes the backend will accept, so the prompt cannot offer one it refuses. */
  workDiskDefaultMb: number;
  workDiskMinMb: number;
  workDiskMaxMb: number;
  volumes: WritableVolumeView[];
}

export interface VolumeActionResult {
  ok: boolean;
  outcome: string;
  busy: boolean;
  message: string;
  path: string;
  drive: number;
  osErr: number;
  wasMounted: boolean;
  blocks: number;
  volumeName: string;
  elapsedMs: number;
  files?: string[];
  folder?: string | null;
}

/** Where a disk currently is. A disk is on one machine or the other, like a USB stick. */
export type VolumeWhere = "mac" | "host" | "arriving" | "unknown" | "off";

export function volumeWhere(
  volume: WritableVolumeView,
  status: Pick<WritableVolumesStatus, "running" | "measured">,
): VolumeWhere {
  if (volume.handedOver) return "host";
  if (!status.running) return "off";
  if (!status.measured) return "unknown";
  if (!volume.present) return volume.attachAtStart ? "arriving" : "off";
  if (volume.mountState === "mounted") return "mac";
  if (volume.mountState === "cannot-measure") return "unknown";
  return "arriving";
}

/**
 * What the row says about this disk's state.
 *
 * `cannot-measure` and "the Mac is not running" produce DIFFERENT sentences from
 * "not mounted", because they are different facts: one is an unreadable VCB queue, one
 * is nothing to read, and only the third is a measured absence.
 */
export function volumeStateLabel(
  volume: WritableVolumeView,
  status: Pick<WritableVolumesStatus, "running" | "measured">,
): string {
  switch (volumeWhere(volume, status)) {
    case "host":
      return "on this computer";
    case "off":
      return status.running ? "not connected" : "ready at next start";
    case "arriving":
      return "waiting for Mac OS";
    case "mac":
      return "on the Mac";
    default:
      return status.running ? "state unknown" : "ready at next start";
  }
}

/**
 * What the host may currently do with this disk.
 *
 * Not decoration: the host's access changes with where the disk is, and a rule the user
 * cannot see is a rule they will violate. The one thing this can never promise is that
 * a write will go through at a given moment -- an open file on the Mac refuses it, and
 * that is only knowable at the moment of the attempt.
 */
export function volumeHostAccessLabel(
  volume: WritableVolumeView,
  status: Pick<WritableVolumesStatus, "running" | "measured">,
): string {
  if (volume.handedOver) return "yours until you put it back";
  if (volume.retainedHandoverDir) return "saved host changes ready to retry";
  if (volume.sessionOnly) return volume.readOnly ? "read-only · this session only" : "this session only";
  if (volume.readOnly) return "read-only on the Mac";
  const where = volumeWhere(volume, status);
  // Same rule as canDropFiles below, so the sentence and the Add Files… button agree.
  return !status.running || where === "mac"
    ? "drop files here any time"
    : "add files once it is on the Mac";
}

export function volumeKindLabel(volume: WritableVolumeView): string {
  if (volume.kind === "work-disk") return "work disk";
  if (volume.kind === "local") return "writable disk";
  return volume.readOnly ? "disc" : "disc · writable copy";
}

export function formatVolumeSize(bytes: number): string {
  if (!bytes) return "";
  if (bytes >= 1024 ** 3) return `${(bytes / 1024 ** 3).toFixed(1)} GB`;
  return `${Math.round(bytes / 1024 ** 2)} MB`;
}

/** The one-line summary a Disks & CDs row shows under the disk's name. */
export function volumeRowSummary(
  volume: WritableVolumeView,
  status: Pick<WritableVolumesStatus, "running" | "measured">,
): string {
  return [
    formatVolumeSize(volume.bytes),
    volumeKindLabel(volume),
    volumeStateLabel(volume, status),
    volumeHostAccessLabel(volume, status),
  ]
    .filter(Boolean)
    .join(" · ");
}

export interface VolumeActionControls {
  canDropFiles: boolean;
  canHandOver: boolean;
  canPutBack: boolean;
  canDetach: boolean;
  canAttach: boolean;
  canRetryPutBack: boolean;
  canDiscardRetained: boolean;
  canRemove: boolean;
}

export function volumeActionControls(
  volume: WritableVolumeView,
  status: Pick<WritableVolumesStatus, "running" | "measured">,
): VolumeActionControls {
  const where = volumeWhere(volume, status);
  if (volume.handedOver) {
    return {
      canDropFiles: false,
      canHandOver: false,
      canPutBack: true,
      canDetach: false,
      canAttach: false,
      canRetryPutBack: false,
      canDiscardRetained: false,
      canRemove: false,
    };
  }
  const onTheMac = where === "mac";
  return {
    // A drop needs somewhere to write, so it needs the image -- but not a mounted
    // guest: with the Mac stopped there is no window to take and no guest to refuse.
    canDropFiles: !volume.retainedHandoverDir && !volume.readOnly && (!status.running || onTheMac),
    canHandOver: !volume.sessionOnly && !volume.retainedHandoverDir && (!status.running || onTheMac),
    canPutBack: false,
    canDetach: status.running && volume.present,
    canAttach: status.running && !volume.present,
    // A stopped Mac owns every attach-at-start disk even though there is no live guest to
    // measure. Retry can therefore open its own fresh coherence window just like hand-over.
    canRetryPutBack: Boolean(volume.retainedHandoverDir) && (!status.running || onTheMac),
    canDiscardRetained: Boolean(volume.retainedHandoverDir),
    canRemove: !volume.retainedHandoverDir,
  };
}

/**
 * Disks a duplicated Mac did not get, as a sentence, or "" when it got them all. Duplicate leaves
 * out a disk stored outside the Mac, and refuses while a disk is open on this computer.
 */
export function disksNotDuplicated(
  source: readonly Pick<WritableVolume, "label" | "session_only">[],
  copy: readonly Pick<WritableVolume, "label">[],
): string {
  const copied = copy.map((volume) => volume.label);
  const missing = source.filter((volume) => {
    if (volume.session_only) return false;
    const at = copied.indexOf(volume.label);
    if (at < 0) return true;
    copied.splice(at, 1);
    return false;
  }).map((volume) => `“${volume.label}”`);
  if (missing.length === 0) return "";
  return `The copy does not include ${missing.join(", ")}: a disk stored outside the Mac stays with the original.`;
}

export type VolumeToastTone = "info" | "success" | "error";

/**
 * How an action's result is announced.
 *
 * A busy refusal is `info`, not `error`: nothing went wrong, the Mac is simply using
 * the disk, and the fix is a sentence the user can act on. It also keeps its message
 * visible long enough to read, because it arrives unprompted.
 */
export function volumeActionToast(result: VolumeActionResult): {
  message: string;
  tone: VolumeToastTone;
  durationMs: number;
} {
  if (result.busy) {
    return {
      message:
        result.message ||
        "The Mac is using a file on this disk. Quit the application using it and try again.",
      tone: "info",
      durationMs: 12000,
    };
  }
  if (!result.ok) {
    return {
      message: result.message || "The Mac would not do that with this disk.",
      tone: "error",
      durationMs: 12000,
    };
  }
  return {
    message: result.message || "Done.",
    tone: "success",
    durationMs: 6000,
  };
}

/**
 * A missing guest driver is an attachment refusal. The creation command has
 * already recorded the disk, so give the user its next step from Drive 2.
 */
export function workDiskCreationToast(
  result: VolumeActionResult,
  name: string,
  status: Pick<WritableVolumesStatus, "running" | "armedAtLaunch"> | null,
): ReturnType<typeof volumeActionToast> {
  if (result.outcome !== "driver-not-installed") {
    return volumeActionToast({
      ...result,
      message: result.message || (result.ok ? `"${name}" is ready.` : ""),
    });
  }
  const next = status?.running && !status.armedAtLaunch
    ? "Shut this Mac down, then start it up again to use it."
    : "Check Drive 2 for its connection status.";
  return { message: `"${name}" was created. ${next}`, tone: "info", durationMs: 12000 };
}

/**
 * Whether the Software Library may offer a writable mount for this Mac right now,
 * and what to say when it may not.
 */
export function libraryWritableAvailability(
  status: Pick<WritableVolumesStatus, "supported" | "reason">,
): { available: boolean; note: string } {
  if (status.supported) {
    return {
      available: true,
      note:
        "Writable titles keep your saves and let installers run. A read-only copy runs the title exactly as published.",
    };
  }
  return {
    available: false,
    note:
      status.reason ||
      "This Mac can only take read-only discs, so nothing you do in a title is kept.",
  };
}

/**
 * Why a disk this Mac owns cannot reach it in this session, or null when it can.
 *
 * The `.Disk` driver is installed from the launch environment, so a Mac that was already
 * running when its first writable volume was created has no driver to attach anything
 * to. The usual case is the first start after installing Mac OS. A guest Restart keeps the
 * same emulator process and launch environment, so only Shut Down then Start Up helps;
 * the note has to say so, or the user restarts and the disk still never arrives.
 */
export function volumesNeedRestartNote(
  status: Pick<WritableVolumesStatus, "running" | "armedAtLaunch" | "volumes">,
): string | null {
  if (!status.running || status.armedAtLaunch || status.volumes.length === 0) return null;
  return "Shut this Mac down, then start it up again to use these disks. Restart is not enough: this Mac was started without support for extra disks.";
}

/**
 * How long a disk may sit on a drive Mac OS has not mounted before it counts as stranded.
 *
 * A healthy mount lands within a few seconds of the attach (measured repeatedly). This is
 * far beyond that, because the cost of being wrong in one direction -- disconnecting a
 * disk that was about to arrive -- is much worse than waiting a little longer.
 */
export const VOLUME_STRANDED_AFTER_MS = 45_000;

/**
 * Has this disk been handed to Mac OS and then left half-present?
 *
 * THE FAILURE THIS EXISTS FOR, measured twice on separate boots: a re-presented volume
 * never gets a VCB, the shipped mount producer spends its three per-drive attempts, and
 * Mac OS raises its unreadable-disk dialog. The Finder then goes MODAL for the rest of
 * the session. On a feature that defaults on, that does not read as "the disk didn't come
 * back" -- it reads as the Mac dying. Leaving the drive occupied by a medium Mac OS has
 * already refused is what keeps offering it that dialog, so the UI takes the disk away
 * again and says so.
 *
 * `cannot-measure` is deliberately NOT stranded. It means the VCB queue head could not be
 * read, which is not a measured absence, and disconnecting a working disk because we
 * could not see it would be a worse bug than the one this guards.
 */
export function volumeIsStranded(
  volume: Pick<WritableVolumeView, "present" | "mountState" | "handedOver">,
  status: Pick<WritableVolumesStatus, "running" | "measured">,
  presentSinceMs: number,
  nowMs: number,
): boolean {
  if (!status.running || !status.measured) return false;
  if (volume.handedOver) return false;
  if (!volume.present) return false;
  if (volume.mountState !== "not-mounted") return false;
  return nowMs - presentSinceMs >= VOLUME_STRANDED_AFTER_MS;
}

/** What the user is told when a disk had to be taken back off the Mac. */
export function strandedVolumeMessage(label: string, recovered: boolean): string {
  return recovered
    ? `Mac OS would not take “${label}”, so it has been disconnected. Try connecting it again; if it keeps happening, restart this Mac.`
    : `Mac OS would not take “${label}”, and it could not be disconnected either. Restart this Mac to clear it.`;
}

/**
 * Count currently active (present and not handed over) writable volumes excluding `incomingPath`,
 * so attaching an additional writable disk prompts once one active writable disk (#1, e.g. Work Disk)
 * is already mounted (`activeWritableCount >= 1`).
 */
export function activeWritableCount(
  volumes: readonly Pick<WritableVolumeView, "present" | "handedOver" | "path">[],
  incomingPath?: string | null,
): number {
  return volumes.filter(
    (v) => v.present && !v.handedOver && (!incomingPath || v.path !== incomingPath),
  ).length;
}

export function needsWritablePersistencePrompt(
  status: Pick<WritableVolumesStatus, "running" | "volumes"> | null | undefined,
  incomingPath?: string | null,
): boolean {
  if (!status?.running) return false;
  return activeWritableCount(status.volumes, incomingPath) >= 1;
}

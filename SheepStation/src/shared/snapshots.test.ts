import { beforeAll, describe, expect, it, vi } from "vitest";
import type { SnapshotSummary } from "./ipc-types.ts";
import {
  SUSPENDED_SNAPSHOT_NAME,
  findActiveSuspendedSnapshot,
  formatSnapshotActionError,
  formatSnapshotRam,
  formatSnapshotTimestamp,
  isSuspendedSnapshot,
  primaryLaunchButtonLabel,
  renderSnapshotsSection,
  runningSnapshotActions,
  snapshotDisplayTitle,
  snapshotEmptyMessage,
  snapshotMetaLine,
  snapshotRowView,
} from "./snapshots.ts";

beforeAll(() => {
  // The shared escaper delegates to a text node; same stub the other suites use.
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;").replaceAll('"', "&quot;");
        },
      };
    },
  });
});

function sampleSnapshot(overrides: Partial<SnapshotSummary> = {}): SnapshotSummary {
  return {
    id: "snap-1733800000000",
    name: null,
    path: "/tmp/mac/snapshots/snap-1733800000000",
    snapshotUuid: "11111111-2222-4333-8444-555555555555",
    snapshotDigest: "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789",
    createdUnixMs: Date.UTC(2026, 11, 10, 14, 30, 5),
    ramSizeBytes: 256 * 1024 * 1024,
    romVersion: "v02.28",
    profile: "newworld-native-product-v0228",
    machineFormFactor: "desktop",
    clockPolicyMode: "frozen",
    macAddress: "52:54:00:12:34:56",
    diskCount: 2,
    writableDiskCount: 1,
    ...overrides,
  };
}

describe("snapshot formatting and state", () => {
  it("formats RAM sizes, digests, timestamps, and metadata cleanly", () => {
    expect(formatSnapshotRam(256 * 1024 * 1024)).toBe("256 MB RAM");
    expect(formatSnapshotRam(1024 * 1024 * 1024)).toBe("1 GB RAM");
    expect(formatSnapshotRam(0)).toBe("0 MB RAM");

    expect(formatSnapshotTimestamp(0)).toBe("Unknown time");
    expect(formatSnapshotTimestamp(Date.UTC(2026, 11, 10, 14, 30, 5))).toMatch(
      /^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}$/,
    );

    const snap = sampleSnapshot({ name: "Before Photoshop 7" });
    expect(snapshotDisplayTitle(snap)).toBe("Before Photoshop 7");
    expect(snapshotMetaLine(snap)).toBe(`${formatSnapshotTimestamp(snap.createdUnixMs)} · 256 MB RAM · 1 disk`);
    expect(snapshotMetaLine(sampleSnapshot({ name: "" }))).toBe("256 MB RAM · 1 disk");
  });

  it("enables Restore only when the Mac is stopped and idle", () => {
    const snap = sampleSnapshot();

    const stopped = snapshotRowView(snap, { isRunning: false, isBusy: false });
    expect(stopped.canRestore).toBe(true);
    expect(stopped.canDelete).toBe(true);

    const running = snapshotRowView(snap, { isRunning: true, isBusy: false });
    expect(running.canRestore).toBe(false);
    expect(running.restoreLabel).toBe("Restore");
    expect(snapshotRowView(sampleSnapshot({ name: "Suspended" }), { isRunning: false, isBusy: false }).restoreLabel)
      .toBe("Resume");
    expect(running.canDelete).toBe(true);
    expect(running.restoreTitle).toContain("Mac");

    const busy = snapshotRowView(snap, { isRunning: false, isBusy: true });
    expect(busy.canRestore).toBe(false);
    expect(busy.canDelete).toBe(false);
  });

  it("can refuse restore during setup without blocking deletion of previous sessions", () => {
    const row = snapshotRowView(sampleSnapshot(), {
      isRunning: false, isBusy: false, restoreRestriction: "Finish OS 9.3 setup first.",
    });
    expect(row.canRestore).toBe(false);
    expect(row.restoreTitle).toBe("Finish OS 9.3 setup first.");
    expect(row.canDelete).toBe(true);
  });

  it("exposes Save Snapshot and Suspend & Close running actions", () => {
    const idleActions = runningSnapshotActions(false);
    expect(idleActions.map((a) => ({ action: a.action, label: a.label, disabled: a.disabled }))).toEqual([
      { action: "save-snapshot", label: "Save Snapshot", disabled: false },
      { action: "suspend-to-disk", label: "Suspend & Close", disabled: false },
    ]);

    const busyActions = runningSnapshotActions(true);
    expect(busyActions.every((a) => a.disabled)).toBe(true);
  });

  it("renders snapshots section with RTC resync toggle when stopped and escapes names", () => {
    const htmlStopped = renderSnapshotsSection({
      macId: "my-mac.sheepvm",
      isRunning: false,
      isBusy: false,
      snapshots: [sampleSnapshot({ name: "Clean <Desktop>" })],
      resyncRtc: true,
      loaded: true,
    });
    expect(htmlStopped).toContain("Clean &lt;Desktop&gt;");
    expect(htmlStopped).toContain("Sync Mac clock to host time");
    expect(htmlStopped).toContain('data-action="restore-snapshot"');
    expect(htmlStopped).toContain('data-action="delete-snapshot"');
    expect(htmlStopped).not.toContain('data-action="restore-snapshot"\n                    data-id="my-mac.sheepvm"\n                    data-snapshot-id="snap-1733800000000"\n                    title="Restore this Mac from this snapshot." disabled');

    const htmlRunning = renderSnapshotsSection({
      macId: "my-mac.sheepvm",
      isRunning: true,
      isBusy: false,
      snapshots: [sampleSnapshot()],
      resyncRtc: false,
      loaded: true,
    });
    expect(htmlRunning).not.toContain("Sync Mac clock to host time");
    expect(htmlRunning).toContain("disabled>Restore</button>");
  });

  it("uses Mac vocabulary and never VM or virtual machine in user-facing copy", () => {
    const samples = [
      snapshotEmptyMessage(true),
      snapshotEmptyMessage(false),
      ...runningSnapshotActions(false).flatMap((a) => [a.label, a.title]),
      snapshotRowView(sampleSnapshot(), { isRunning: true, isBusy: false }).restoreTitle,
      snapshotRowView(sampleSnapshot(), { isRunning: false, isBusy: false }).restoreTitle,
      snapshotRowView(sampleSnapshot(), { isRunning: false, isBusy: true }).restoreTitle,
      renderSnapshotsSection({
        macId: "mac-1",
        isRunning: false,
        isBusy: true,
        busyLabel: "Saving snapshot…",
        snapshots: [sampleSnapshot({ name: "Saved State" })],
        resyncRtc: false,
        loaded: true,
      }),
    ];
    for (const copy of samples) {
      expect(copy).not.toMatch(/\bVMs?\b/);
      expect(copy.toLowerCase()).not.toContain("virtual machine");
    }
  });

  it("formats actionable snapshot refusals cleanly without VM vocabulary", () => {
    const extfsSave = formatSnapshotActionError("save", "refused: ExtFS has open host file handles");
    expect(extfsSave).toBe(
      "Couldn't save snapshot: close any open files in the Shared Folder inside Mac OS and try again.",
    );

    const extfsSuspend = formatSnapshotActionError(
      "suspend",
      "Snapshot save refused: ExtFS has open host file handles",
    );
    expect(extfsSuspend).toBe(
      "Couldn't suspend this Mac: close any open files in the Shared Folder inside Mac OS and try again.",
    );

    const dmaNewWorld = formatSnapshotActionError(
      "suspend",
      "refused: NewWorld device has in-flight DMA",
    );
    expect(dmaNewWorld).toContain("Couldn't suspend this Mac:");
    expect(dmaNewWorld.toLowerCase()).toContain("busy with disk or network activity");
    expect(dmaNewWorld.toLowerCase()).toContain("try again");

    const dmaGmac = formatSnapshotActionError("save", "refused: GMAC has in-flight DMA");
    expect(dmaGmac).toContain("Couldn't save snapshot:");
    expect(dmaGmac.toLowerCase()).toContain("busy with disk or network activity");

    const shaMismatch = formatSnapshotActionError(
      "restore",
      "disk 'hd0' sha256 mismatch (modified disk refused): snapshot=abc runtime=def",
    );
    expect(shaMismatch).toBe(
      "Couldn't restore this Mac from snapshot: a disk image changed since this snapshot was saved, so SheepStation refused to restore it.",
    );

    const modifiedDisk = formatSnapshotActionError("restore", "modified disk refused");
    expect(modifiedDisk).toBe(shaMismatch);

    const sizeMismatch = formatSnapshotActionError("restore", "bundled disk 'hd0' size mismatch");
    expect(sizeMismatch).toBe(shaMismatch);

    const notRunningSave = formatSnapshotActionError("save", "That Mac is not running");
    expect(notRunningSave).toBe(
      "Couldn't save snapshot: this Mac isn't running. Start this Mac first and try again.",
    );

    const notConnectedSuspend = formatSnapshotActionError("suspend", "RPC socket not connected");
    expect(notConnectedSuspend).toBe(
      "Couldn't suspend this Mac: this Mac isn't running. Start this Mac first and try again.",
    );

    const strippedPrefix = formatSnapshotActionError(
      "save",
      new Error("Error: Snapshot save refused: refused: CPU is not parked at execute_depth == 1"),
    );
    expect(strippedPrefix).toBe("Couldn't save snapshot: CPU is not parked at execute_depth == 1");

    const noDoubleLead = formatSnapshotActionError(
      "suspend",
      "Couldn't suspend this Mac: Error: disk write failed",
    );
    expect(noDoubleLead).toBe("Couldn't suspend this Mac: disk write failed");

    const emptyFallback = formatSnapshotActionError("restore", "");
    expect(emptyFallback).toBe("Couldn't restore this Mac from snapshot.");

    const startupExit = formatSnapshotActionError(
      "restore",
      "Snapshot restore failed during Mac startup",
    );
    expect(startupExit).toBe(
      "Couldn't restore this Mac from snapshot: this Mac exited during startup.",
    );

    const startupRefusedDigest = formatSnapshotActionError(
      "restore",
      "Snapshot restore refused: disk 'ata0' sha256 mismatch (modified disk refused): snapshot=aa runtime=bb",
    );
    expect(startupRefusedDigest).toBe(
      "Couldn't restore this Mac from snapshot: a disk image changed since this snapshot was saved, so SheepStation refused to restore it.",
    );

    const incompatibleFormat = formatSnapshotActionError(
      "restore",
      "snapshot format_version mismatch: got 2, expected 1",
    );
    expect(incompatibleFormat).toBe(
      "Couldn't restore this Mac from snapshot: this snapshot was created by an incompatible version of SheepStation and cannot be restored.",
    );

    const incompatibleSchema = formatSnapshotActionError(
      "restore",
      "unsupported TLV section schema_version for kDevices: got 2, expected 1",
    );
    expect(incompatibleSchema).toBe(incompatibleFormat);

    const deleteErr = formatSnapshotActionError(
      "delete",
      "Couldn't delete snapshot: Error: Permission denied",
    );
    expect(deleteErr).toBe("Couldn't delete snapshot: Permission denied");

    const vmSanitized = formatSnapshotActionError(
      "save",
      "VM is busy; virtual machine snapshots and VMs cannot run here",
    );
    expect(vmSanitized).toBe(
      "Couldn't save snapshot: Mac is busy; Mac snapshots and Macs cannot run here",
    );

    const allMessages = [
      extfsSave,
      extfsSuspend,
      dmaNewWorld,
      dmaGmac,
      shaMismatch,
      modifiedDisk,
      sizeMismatch,
      notRunningSave,
      notConnectedSuspend,
      strippedPrefix,
      noDoubleLead,
      emptyFallback,
      startupExit,
      startupRefusedDigest,
      incompatibleFormat,
      incompatibleSchema,
      deleteErr,
      vmSanitized,
    ];
    for (const msg of allMessages) {
      expect(msg).not.toMatch(/\bVMs?\b/);
      expect(msg.toLowerCase()).not.toContain("virtual machine");
    }
  });

  it("identifies active suspended snapshots and formats the primary launch button label", () => {
    const regular = sampleSnapshot({ id: "snap-1", name: "Golden" });
    const unnamed = sampleSnapshot({ id: "snap-2", name: null });
    const suspended = sampleSnapshot({ id: "snap-3", name: SUSPENDED_SNAPSHOT_NAME });

    expect(isSuspendedSnapshot(regular)).toBe(false);
    expect(isSuspendedSnapshot(unnamed)).toBe(false);
    expect(isSuspendedSnapshot(suspended)).toBe(true);

    expect(findActiveSuspendedSnapshot([regular, unnamed])).toBeNull();
    expect(findActiveSuspendedSnapshot([regular, suspended, unnamed])).toEqual(suspended);

    expect(primaryLaunchButtonLabel(false)).toBe("Start Up");
    expect(primaryLaunchButtonLabel(true)).toBe("Resume");
  });
});

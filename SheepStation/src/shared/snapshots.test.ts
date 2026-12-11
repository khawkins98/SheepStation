import { beforeAll, describe, expect, it, vi } from "vitest";
import type { SnapshotSummary } from "./ipc-types.ts";
import {
  formatSnapshotRam,
  formatSnapshotTimestamp,
  renderSnapshotsSection,
  runningSnapshotActions,
  shortSnapshotDigest,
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

    expect(shortSnapshotDigest("ABCDEF0123456789abcdef")).toBe("abcdef012345");
    expect(shortSnapshotDigest("")).toBe("unknown");

    expect(formatSnapshotTimestamp(0)).toBe("Unknown time");
    expect(formatSnapshotTimestamp(Date.UTC(2026, 11, 10, 14, 30, 5))).toMatch(
      /^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}$/,
    );

    const snap = sampleSnapshot({ name: "Before Photoshop 7" });
    expect(snapshotDisplayTitle(snap)).toBe("Before Photoshop 7");
    expect(snapshotMetaLine(snap)).toBe("256 MB RAM · Digest abcdef012345 · ROM v02.28 · 1 disk");
  });

  it("enables Restore only when the Mac is stopped and idle", () => {
    const snap = sampleSnapshot();

    const stopped = snapshotRowView(snap, { isRunning: false, isBusy: false });
    expect(stopped.canRestore).toBe(true);
    expect(stopped.canDelete).toBe(true);

    const running = snapshotRowView(snap, { isRunning: true, isBusy: false });
    expect(running.canRestore).toBe(false);
    expect(running.canDelete).toBe(true);
    expect(running.restoreTitle).toContain("Mac");

    const busy = snapshotRowView(snap, { isRunning: false, isBusy: true });
    expect(busy.canRestore).toBe(false);
    expect(busy.canDelete).toBe(false);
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
});

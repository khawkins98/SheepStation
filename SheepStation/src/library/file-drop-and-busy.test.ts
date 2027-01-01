import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const {
  invokeMock,
  emitMock,
  emitToMock,
  askConfirmMock,
  showForgetVolumeModalMock,
  openModalMock,
  stageAndInsertMock,
  showToastMock,
  webviewCtorMock,
  webviewGetByLabelMock,
} = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  emitToMock: vi.fn(async () => {}),
  askConfirmMock: vi.fn(async () => true),
  showForgetVolumeModalMock: vi.fn(async () => "keep"),
  openModalMock: vi.fn(async () => true),
  stageAndInsertMock: vi.fn<(_id: string, path: string, opts?: unknown) => Promise<void>>(async () => {}),
  showToastMock: vi.fn(),
  webviewCtorMock: vi.fn(),
  webviewGetByLabelMock: vi.fn(async () => null),
}));

vi.mock("@tauri-apps/api/core", () => ({
  invoke: invokeMock,
}));

vi.mock("@tauri-apps/api/event", () => ({
  emit: emitMock,
  emitTo: emitToMock,
}));

vi.mock("@tauri-apps/api/window", () => ({
  getCurrentWindow: () => ({
    close: vi.fn(async () => {}),
    show: vi.fn(async () => {}),
    unminimize: vi.fn(async () => {}),
    setFocus: vi.fn(async () => {}),
  }),
  availableMonitors: vi.fn(async () => []),
  primaryMonitor: vi.fn(async () => null),
}));

vi.mock("@tauri-apps/api/webviewWindow", () => {
  class MockWebviewWindow {
    static getByLabel = webviewGetByLabelMock;
    constructor(...args: unknown[]) {
      webviewCtorMock(...args);
    }
    once = vi.fn();
    show = vi.fn(async () => {});
    unminimize = vi.fn(async () => {});
    setFocus = vi.fn(async () => {});
  }
  return { WebviewWindow: MockWebviewWindow };
});

vi.mock("html2canvas", () => ({
  default: vi.fn(),
}));

vi.mock("../shared/ask.ts", () => ({
  askConfirm: askConfirmMock,
  askText: vi.fn(async () => null),
  renderConfirmActions: () => "",
}));

vi.mock("../shared/toast.ts", () => ({
  showToast: showToastMock,
}));

vi.mock("../shared/modal-shell.ts", async () => {
  const actual = await vi.importActual<typeof import("../shared/modal-shell.ts")>("../shared/modal-shell.ts");
  return {
    ...actual,
    openModal: openModalMock,
  };
});

vi.mock("./media-modals.ts", async () => {
  const actual = await vi.importActual<typeof import("./media-modals.ts")>("./media-modals.ts");
  return {
    ...actual,
    showForgetVolumeModal: showForgetVolumeModalMock,
    stageAndInsert: stageAndInsertMock,
    refreshWritableVolumes: vi.fn(async () => null),
    volumeLabelFor: () => "Work Disk",
  };
});

import type { VmProfile } from "../shared/ipc-types.ts";
import { chooseDropTargetVm } from "../shared/drop-target.ts";
import { renameOfferPlan } from "../shared/hfs-names.ts";
import { store } from "../state/app-store.ts";
import { copyFilesOntoVolume } from "./media-modals.ts";
import {
  OPEN_INSPECTOR_EVENT,
  handleFileDrop,
  handleLibraryAction,
  openInspectorWindow,
  startMac,
} from "./library-actions.ts";

describe("library-actions FIFO drops, storage-busy wrapping, snapshot re-check, and delegation", () => {
  let busyElRemoved: boolean;

  beforeEach(() => {
    invokeMock.mockReset();
    emitMock.mockClear();
    emitToMock.mockClear();
    askConfirmMock.mockReset();
    askConfirmMock.mockResolvedValue(true);
    showForgetVolumeModalMock.mockReset();
    showForgetVolumeModalMock.mockResolvedValue("keep");
    openModalMock.mockReset();
    openModalMock.mockResolvedValue(true);
    stageAndInsertMock.mockReset();
    stageAndInsertMock.mockResolvedValue(undefined);
    showToastMock.mockClear();
    webviewCtorMock.mockClear();
    webviewGetByLabelMock.mockReset();
    webviewGetByLabelMock.mockResolvedValue(null);

    store.isSettingsWindow = false;
    store.isAssistantWindow = false;
    store.currentView = "library";
    store.vms = [{ id: "mac-1", name: "Mac OS 9.2.2" } as VmProfile];
    store.runningVmIds = new Set(["mac-1"]);
    store.selectedVmId = "mac-1";
    store.snapshotBusyByVm.clear();
    store.snapshotsByVm.clear();
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    store.hooks.render = vi.fn();
    store.hooks.loadVms = vi.fn(async () => store.vms);

    busyElRemoved = false;
    const elements = new Map<string, unknown>();
    vi.stubGlobal("localStorage", {
      getItem: () => null,
      setItem: () => {},
      removeItem: () => {},
    });
    vi.stubGlobal("document", {
      body: {
        appendChild: (node: { id: string }) => {
          elements.set(node.id, node);
        },
      },
      getElementById: (id: string) => elements.get(id) ?? null,
      querySelector: (sel: string) =>
        sel === '.vm-row[aria-selected="true"]' ? { dataset: { id: "mac-1" } } : null,
      createElement: () => {
        let text = "";
        return {
          id: "",
          className: "",
          innerHTML: "",
          set textContent(v: string) { text = v; },
          get textContent() { return text; },
          setAttribute: () => {},
          querySelector: () => null,
          remove() {
            busyElRemoved = true;
            elements.delete(this.id);
          },
        };
      },
    });
  });

  afterEach(() => {
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    store.snapshotBusyByVm.clear();
    vi.unstubAllGlobals();
  });

  it("FIFO-serializes concurrent handleFileDrop calls even when an earlier drop fails", async () => {
    const order: string[] = [];
    let releaseFirst!: () => void;
    invokeMock.mockResolvedValue(false);

    stageAndInsertMock
      .mockImplementationOnce(async (_id: string, path: string) => {
        order.push(`start:${path}`);
        await new Promise<void>((resolve) => { releaseFirst = resolve; });
        order.push(`fail:${path}`);
        throw new Error("first drop failed");
      })
      .mockImplementationOnce(async (_id: string, path: string) => {
        order.push(`start:${path}`);
        order.push(`done:${path}`);
      });

    const first = handleFileDrop(["/tmp/first.iso"]);
    const second = handleFileDrop(["/tmp/second.iso"]);

    await vi.waitFor(() => expect(order).toEqual(["start:/tmp/first.iso"]));
    // Second drop has not started while first is still running.
    expect(order).not.toContain("start:/tmp/second.iso");

    releaseFirst();
    await expect(first).rejects.toThrow("first drop failed");
    await second;

    expect(order).toEqual([
      "start:/tmp/first.iso",
      "fail:/tmp/first.iso",
      "start:/tmp/second.iso",
      "done:/tmp/second.iso",
    ]);
  });

  it("wraps delete, discard-retained-handover, and forget-writable-volume in withStorageBusy", async () => {
    const busyDuringInvoke: Record<string, boolean> = {};
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "delete_vm" || cmd === "discard_retained_handover" || cmd === "forget_writable_volume") {
        busyDuringInvoke[cmd] = store.storageBusy !== null;
      }
      if (cmd === "list_vms") return [];
      if (cmd === "library_load_error") return null;
      if (cmd === "forget_writable_volume") return { ok: true, message: "Removed" };
      return null;
    });

    const target = { dataset: { volume: "/tmp/work.dsk" } } as unknown as HTMLElement;
    await handleLibraryAction("delete", target, "mac-1", vi.fn());
    await handleLibraryAction("discard-retained-handover", target, "mac-1", vi.fn());
    await handleLibraryAction("forget-writable-volume", target, "mac-1", vi.fn());

    expect(busyDuringInvoke).toEqual({
      delete_vm: true,
      discard_retained_handover: true,
      forget_writable_volume: true,
    });
    expect(store.storageBusy).toBeNull();
    expect(busyElRemoved).toBe(true);
  });

  it.each(["success", "cancel", "failure", "refresh failure"])("signals only committed Settings restores (%s)", async (outcome) => {
    store.isSettingsWindow = true;
    store.currentView = "settings";
    store.runningVmIds.clear();
    askConfirmMock.mockResolvedValueOnce(outcome !== "cancel");
    if (outcome === "refresh failure") emitMock.mockRejectedValueOnce(new Error("Event unavailable"));
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "restore_vm_backup") {
        if (outcome === "failure") throw new Error("Backup unavailable");
        return "Restored";
      }
      if (cmd === "list_vms") return store.vms;
      if (cmd === "list_vm_backups") return [];
      return null;
    });
    const target = { dataset: { backupId: "partial" } } as unknown as HTMLElement;
    await handleLibraryAction("restore-backup", target, "mac-1", vi.fn());
    const restores = invokeMock.mock.calls.filter(([cmd]) => cmd === "restore_vm_backup");
    expect(restores).toHaveLength(outcome === "cancel" ? 0 : 1);
    if (outcome === "success" || outcome === "refresh failure") {
      expect(emitMock).toHaveBeenCalledWith("vm-updated", { id: "mac-1" });
      expect(showToastMock).toHaveBeenCalledWith("Restored", "success", expect.any(Number));
      if (outcome === "refresh failure") {
        expect(showToastMock).toHaveBeenCalledWith(expect.stringContaining("Reopen SheepStation"), "error");
      }
    } else {
      expect(emitMock).not.toHaveBeenCalled();
    }
  });

  it("re-checks snapshotBusyByVm after askConfirm in delete-snapshot before invoking delete_vm_snapshot", async () => {
    askConfirmMock.mockImplementationOnce(async () => {
      // Simulate another snapshot operation starting while the confirm dialog is open.
      store.snapshotBusyByVm.set("mac-1", "Saving snapshot…");
      return true;
    });

    const target = { dataset: { snapshotId: "snap-1" } } as unknown as HTMLElement;
    await handleLibraryAction("delete-snapshot", target, "mac-1", vi.fn());

    expect(invokeMock).not.toHaveBeenCalledWith("delete_vm_snapshot", expect.anything());
    expect(store.snapshotBusyByVm.get("mac-1")).toBe("Saving snapshot…");
  });

  describe("restores that would undo newer work", () => {
    const suspended = { id: "snap-s", name: "Suspended", createdUnixMs: 1_798_517_631_730 };
    const saved = { id: "snap-1", name: "Before install", createdUnixMs: 1_798_516_127_822 };
    const restored = () => invokeMock.mock.calls.filter(([cmd]) => cmd === "restore_vm_snapshot").length;
    const click = (snapshotId: string) =>
      handleLibraryAction("restore-snapshot", { dataset: { snapshotId } } as unknown as HTMLElement, "mac-1", vi.fn());
    const disksChanged = (answer: () => Promise<boolean>) => invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "snapshot_disks_changed") return answer();
      return cmd === "list_vm_snapshots" ? [suspended, saved] : null;
    });

    beforeEach(() => {
      store.runningVmIds = new Set();
      store.pendingStarts.clear();
      store.snapshotsByVm.set("mac-1", [suspended, saved] as never);
      store.snapshotsLoadedForVm.add("mac-1");
      askConfirmMock.mockResolvedValue(false);
    });

    it("asks before going back to a saved snapshot, and Cancel restores nothing", async () => {
      disksChanged(async () => false);
      await click("snap-1");
      expect(askConfirmMock).toHaveBeenCalledWith(expect.objectContaining({ id: "restore-snapshot-confirm" }));
      expect(restored()).toBe(0);
    });

    it.each([
      ["changed disks", async () => true],
      ["disks it cannot check", async () => { throw new Error("unreadable"); }],
    ])("asks before resuming over %s, from Resume and from the snapshot", async (_name, answer) => {
      disksChanged(answer);
      await startMac("mac-1");
      await click("snap-s");
      expect(askConfirmMock).toHaveBeenCalledTimes(2);
      expect(askConfirmMock).toHaveBeenCalledWith(expect.objectContaining({ id: "resume-changed-confirm" }));
      expect(restored()).toBe(0);
      expect(store.pendingStarts.has("mac-1")).toBe(false);
    });

    it("resumes without a question while the disks are as the suspend left them", async () => {
      disksChanged(async () => false);
      await click("snap-s");
      expect(askConfirmMock).not.toHaveBeenCalled();
      expect(restored()).toBe(1);
    });
  });

  it("delegates openInspectorWindow to main via emitTo when invoked from configuration-*", async () => {
    store.isSettingsWindow = true;
    await openInspectorWindow("mac-1");

    expect(emitToMock).toHaveBeenCalledWith("main", OPEN_INSPECTOR_EVENT, { id: "mac-1" });
    expect(webviewCtorMock).not.toHaveBeenCalled();
  });

  it("canceling file drop before confirmation writes zero times and retargeting A -> B copies once to B", async () => {
    const rename = [{ folder: "", from: "Notes:Draft.txt", to: "Notes-Draft.txt" }];
    const droppedOn: Array<{ id: string; path: string; files: string[] }> = [];

    invokeMock.mockImplementation(async (cmd: string, args: Record<string, unknown>) => {
      if (cmd === "preview_drop_name_changes") return rename;
      if (cmd === "drop_files_on_volume") {
        droppedOn.push(args as { id: string; path: string; files: string[] });
        return {
          ok: true,
          busy: false,
          outcome: "ok",
          volumeName: "Work Disk B",
          message: "'Notes-Draft.txt' is on Work Disk B now.",
          files: ["Notes-Draft.txt"],
        };
      }
      return null;
    });

    // 1. User drops onto Machine A and cancels the pre-confirmation rename modal.
    openModalMock.mockResolvedValueOnce(false);
    await copyFilesOntoVolume("mac-a", "/vms/mac-a/work-a.dsk", ["/tmp/Notes:Draft.txt"]);
    expect(droppedOn).toEqual([]);
    expect(showToastMock).toHaveBeenCalledWith(
      expect.stringContaining("Nothing was copied"),
      "info",
      5000,
    );

    // 2. User retargets the drop onto Machine B and confirms -> exactly 1 copy to B, 0 to A.
    openModalMock.mockResolvedValueOnce(true);
    await copyFilesOntoVolume("mac-b", "/vms/mac-b/work-b.dsk", ["/tmp/Notes:Draft.txt"]);
    expect(droppedOn).toEqual([
      {
        id: "mac-b",
        path: "/vms/mac-b/work-b.dsk",
        files: ["/tmp/Notes:Draft.txt"],
      },
    ]);
    expect(store.storageBusy).toBeNull();
  });

  it("ignores a second Screenshot click while the first is being saved, then accepts another", async () => {
    let finish!: (src: string) => void;
    invokeMock.mockImplementationOnce(() => new Promise((resolve) => { finish = resolve as typeof finish; }));
    const target = { dataset: {} } as unknown as HTMLElement;
    const first = handleLibraryAction("capture-sdl3-screenshot", target, "mac-1", vi.fn());
    await handleLibraryAction("capture-sdl3-screenshot", target, "mac-1", vi.fn());
    const saves = () => invokeMock.mock.calls.filter(([cmd]) => cmd === "save_vm_screenshot").length;
    expect(saves()).toBe(1);
    finish("data:image/png;base64,");
    await first;
    expect(showToastMock).toHaveBeenCalledWith(expect.stringContaining("SheepStation Screenshots"), "success", 6000);
    await handleLibraryAction("capture-sdl3-screenshot", target, "mac-1", vi.fn());
    expect(saves()).toBe(2);
  });

  it("surfaces running-disk busy refusal without retrying or mutating target", async () => {
    let dropCalls = 0;
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "preview_drop_name_changes") return [];
      if (cmd === "drop_files_on_volume") {
        dropCalls += 1;
        return {
          ok: false,
          busy: true,
          outcome: "refused-busy",
          volumeName: "Work Disk A",
          message: "Work Disk A is busy in the running Mac.",
          files: [],
        };
      }
      return null;
    });

    await copyFilesOntoVolume("mac-a", "/vms/mac-a/work-a.dsk", ["/tmp/DropPayload.bin"]);
    expect(dropCalls).toBe(1);
    expect(showToastMock).toHaveBeenCalledWith(
      expect.stringContaining("busy"),
      expect.any(String),
      expect.any(Number),
    );
    expect(store.storageBusy).toBeNull();
  });

  it("enforces cancel-before-commit and ambiguous-target refusal contracts (mutant controls)", () => {
    const cancelPlan = renameOfferPlan(
      false,
      [{ folder: "", from: "A:B.txt", to: "A-B.txt" }],
      "Nothing was copied.",
    );
    expect(cancelPlan.action).toBe("tell");
    expect(cancelPlan.action).not.toBe("proceed");

    // Two running machines with no explicit selection must refuse rather than guess Machine A.
    const ambiguous = chooseDropTargetVm({
      vms: [{ id: "mac-a" }, { id: "mac-b" }],
      runningVmIds: new Set(["mac-a", "mac-b"]),
      selectedVmId: null,
    });
    expect(ambiguous).toEqual({ kind: "refuse", reason: "ambiguous" });

    // Retargeting selection explicitly to Machine B selects Machine B and never Machine A.
    const retargeted = chooseDropTargetVm({
      vms: [{ id: "mac-a" }, { id: "mac-b" }],
      runningVmIds: new Set(["mac-a", "mac-b"]),
      selectedVmId: "mac-b",
    });
    expect(retargeted).toEqual({ kind: "vm", id: "mac-b" });
  });
});

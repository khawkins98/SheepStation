import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const {
  invokeMock,
  emitMock,
  emitToMock,
  askConfirmMock,
  askTextMock,
  openModalMock,
  showToastMock,
} = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  emitToMock: vi.fn(async () => {}),
  askConfirmMock: vi.fn(async () => true),
  askTextMock: vi.fn(async () => null as string | null),
  openModalMock: vi.fn(async () => true),
  showToastMock: vi.fn(),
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
    static getByLabel = vi.fn(async () => null);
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
  askText: askTextMock,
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

vi.mock("../settings/prefs-cache.ts", async (importOriginal) => {
  const actual = await importOriginal<typeof import("../settings/prefs-cache.ts")>();
  return {
    ...actual,
    getPref: vi.fn(() => ""),
    getPrefs: vi.fn(() => []),
    loadVmPrefs: vi.fn(async () => {}),
    prefsLoadedFor: vi.fn(() => null),
  };
});

import type { SnapshotSummary, VmProfile } from "../shared/ipc-types.ts";
import { store } from "../state/app-store.ts";
import { handleLibraryAction, isEligibleFaithful922ForCloneUpgrade } from "./library-actions.ts";

function makeEligibleMac(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "mac-922",
    name: "Classic 9.2.2",
    rom_path: "",
    ram_mb: 256,
    disk_paths: ["/tmp/mac-922/system.dsk"],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    ati_graphics: false,
    storage_topology: "native-separate-v1",
    newworld_boot_role: "installed",
    os_target: "macos922",
    machine_capability: null,
    ...over,
  };
}

describe("Clone & Upgrade to OS 9.3 UI (#360)", () => {
  beforeEach(() => {
    invokeMock.mockReset();
    invokeMock.mockResolvedValue([]);
    emitMock.mockClear();
    askTextMock.mockReset();
    askTextMock.mockResolvedValue(null);
    showToastMock.mockClear();

    store.isSettingsWindow = false;
    store.isAssistantWindow = false;
    store.currentView = "library";
    store.vms = [makeEligibleMac()];
    store.runningVmIds = new Set();
    store.selectedVmId = "mac-922";
    store.snapshotsByVm.clear();
    store.snapshotsLoadedForVm.clear();
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    store.hooks.render = vi.fn();
    store.hooks.loadVms = vi.fn(async () => store.vms);

    vi.stubGlobal("localStorage", {
      getItem: () => null,
      setItem: () => {},
      removeItem: () => {},
    });
    vi.stubGlobal("document", {
      body: { appendChild: vi.fn() },
      getElementById: () => null,
      querySelector: () => null,
      createElement: () => {
        let text = "";
        let html = "";
        return {
          id: "",
          className: "",
          set textContent(value: string) { text = value; },
          get textContent() { return text; },
          set innerHTML(value: string) { html = value; },
          get innerHTML() {
            if (html) return html;
            return text
              .replaceAll("&", "&amp;")
              .replaceAll("<", "&lt;")
              .replaceAll(">", "&gt;")
              .replaceAll('"', "&quot;");
          },
          setAttribute: () => {},
          querySelector: () => null,
          remove: () => {},
        };
      },
    });
  });

  afterEach(() => {
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    store.snapshotsByVm.clear();
    store.snapshotsLoadedForVm.clear();
    store.pendingStarts.clear();
    vi.unstubAllGlobals();
  });

  it("identifies eligible faithful 9.2.2 Macs and excludes ineligible profiles", () => {
    expect(isEligibleFaithful922ForCloneUpgrade(makeEligibleMac())).toBe(true);
    expect(isEligibleFaithful922ForCloneUpgrade(makeEligibleMac({ machine_capability: "enhanced" }))).toBe(false);
    expect(isEligibleFaithful922ForCloneUpgrade(makeEligibleMac({ disposable: true }))).toBe(false);
    expect(isEligibleFaithful922ForCloneUpgrade(makeEligibleMac({ machine_target: "oldworld" }))).toBe(false);
    expect(isEligibleFaithful922ForCloneUpgrade(makeEligibleMac({ system_architecture: "newclassic" }))).toBe(false);
    expect(isEligibleFaithful922ForCloneUpgrade(makeEligibleMac({ os_target: "macos921" }))).toBe(false);
    expect(isEligibleFaithful922ForCloneUpgrade(makeEligibleMac({ newworld_boot_role: "installer" }))).toBe(false);
  });

  it("prompts via in-app modal, leaves original untouched on cancel, and selects new enhanced clone on confirm", async () => {
    const original = makeEligibleMac();
    const upgraded = makeEligibleMac({
      id: "mac-93",
      name: "Classic 9.2.2 (OS 9.3)",
      machine_capability: "enhanced",
    });
    store.vms = [original];
    store.snapshotsByVm.set("mac-922", []);
    store.snapshotsLoadedForVm.add("mac-922");

    // Cancel keeps original untouched and never invokes clone_and_upgrade_vm.
    askTextMock.mockResolvedValueOnce(null);
    const target = { dataset: { name: original.name } } as unknown as HTMLElement;
    await handleLibraryAction("clone-and-upgrade", target, "mac-922", vi.fn());
    expect(askTextMock).toHaveBeenCalledTimes(1);
    expect(invokeMock).not.toHaveBeenCalledWith("clone_and_upgrade_vm", expect.anything());
    expect(store.selectedVmId).toBe("mac-922");

    // Confirm calls clone_and_upgrade_vm and selects the new enhanced clone.
    const createdClone = { ...upgraded, name: "My OS 9.3 Mac" };
    askTextMock.mockResolvedValueOnce("My OS 9.3 Mac");
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "clone_and_upgrade_vm") {
        store.vms = [original, createdClone];
        return createdClone;
      }
      if (cmd === "list_vms") return [original, createdClone];
      if (cmd === "library_load_error") return null;
      if (cmd === "list_vm_snapshots") return [];
      return [];
    });

    await handleLibraryAction("clone-and-upgrade", target, "mac-922", vi.fn());
    expect(invokeMock).toHaveBeenCalledWith("clone_and_upgrade_vm", {
      id: "mac-922",
      newName: "My OS 9.3 Mac",
    });
    expect(store.selectedVmId).toBe("mac-93");
    expect(store.vms.find((v) => v.id === "mac-922")?.machine_capability).toBeNull();
    expect(showToastMock).toHaveBeenCalledWith(
      expect.stringContaining("Your original Mac is untouched"),
      "success",
      8000,
    );
  });

  it("refuses clone-and-upgrade when running, starting, or suspended", async () => {
    const original = makeEligibleMac();
    store.vms = [original];
    const target = { dataset: { name: original.name } } as unknown as HTMLElement;

    store.runningVmIds = new Set(["mac-922"]);
    await handleLibraryAction("clone-and-upgrade", target, "mac-922", vi.fn());
    expect(askTextMock).not.toHaveBeenCalled();

    store.runningVmIds = new Set();
    store.pendingStarts.add("mac-922");
    await handleLibraryAction("clone-and-upgrade", target, "mac-922", vi.fn());
    expect(askTextMock).not.toHaveBeenCalled();
    expect(showToastMock).toHaveBeenCalledWith(
      expect.stringContaining("finish starting"),
      "info",
      6000,
    );

    store.pendingStarts.delete("mac-922");
    const suspended: SnapshotSummary = {
      id: "susp-1",
      name: "Suspended",
      path: "/tmp/mac-922/snapshots/susp-1",
      snapshotUuid: "uuid-s",
      snapshotDigest: "0".repeat(64),
      createdUnixMs: 1000,
      ramSizeBytes: 256 * 1024 * 1024,
      romVersion: "v02.28",
      profile: "newworld-native-product-v0228",
      machineFormFactor: "desktop",
      machineCapability: "faithful",
      clockPolicyMode: "host",
      macAddress: "00:11:22:33:44:55",
      diskCount: 1,
      writableDiskCount: 1,
    };
    store.snapshotsByVm.set("mac-922", [suspended]);
    store.snapshotsLoadedForVm.add("mac-922");
    await handleLibraryAction("clone-and-upgrade", target, "mac-922", vi.fn());
    expect(askTextMock).not.toHaveBeenCalled();
    expect(showToastMock).toHaveBeenCalledWith(
      expect.stringContaining("Suspended"),
      "error",
      8000,
    );
  });
});

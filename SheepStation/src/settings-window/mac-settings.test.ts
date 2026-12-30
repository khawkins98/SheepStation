import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const {
  invokeMock,
  emitMock,
  emitToMock,
  askConfirmMock,
  pickFileMock,
  showToastMock,
  webviewCtorMock,
  webviewGetByLabelMock,
} = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  emitToMock: vi.fn(async () => {}),
  askConfirmMock: vi.fn(async () => true),
  pickFileMock: vi.fn(),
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
    setTitle: vi.fn(async () => {}),
  }),
}));

vi.mock("@tauri-apps/api/webviewWindow", () => {
  class MockWebviewWindow {
    static getByLabel = webviewGetByLabelMock;
    constructor(...args: unknown[]) {
      webviewCtorMock(...args);
    }
    once = vi.fn();
    setFocus = vi.fn(async () => {});
    show = vi.fn(async () => {});
  }
  return { WebviewWindow: MockWebviewWindow };
});

vi.mock("@tauri-apps/plugin-shell", () => ({
  open: vi.fn(async () => {}),
}));

vi.mock("../shared/pick-file.ts", () => ({
  pickFile: pickFileMock,
}));

vi.mock("../shared/ask.ts", () => ({
  askConfirm: askConfirmMock,
  askText: vi.fn(async () => null),
}));

vi.mock("../shared/toast.ts", () => ({
  showToast: showToastMock,
}));

vi.mock("../settings/prefs-cache.ts", () => ({
  getPref: () => "",
  loadVmPrefs: vi.fn(async () => {}),
  prefsLoadedFor: () => null,
  setPrefsLoadedFor: vi.fn(),
}));

import type { SnapshotSummary, VmProfile } from "../shared/ipc-types.ts";
import { store } from "../state/app-store.ts";
import { OPEN_APP_SETTINGS_EVENT, openAppSettingsWindow } from "./app-settings.ts";
import {
  TRACKED_CONFIGURATION_SAVE_ACTIONS,
  applyMachineCapabilitySetting,
  finishConfigurationSave,
  handleSettingsAction,
  waitForConfigurationSaves,
} from "./mac-settings.ts";

describe("mac-settings save tracking and error handling", () => {
  beforeEach(() => {
    invokeMock.mockReset();
    emitMock.mockClear();
    emitToMock.mockClear();
    askConfirmMock.mockReset();
    askConfirmMock.mockResolvedValue(true);
    pickFileMock.mockReset();
    showToastMock.mockClear();
    webviewCtorMock.mockClear();
    webviewGetByLabelMock.mockReset();
    webviewGetByLabelMock.mockResolvedValue(null);

    store.isSettingsWindow = true;
    store.isAssistantWindow = false;
    store.selectedVmId = "mac-1";
    store.vms = [];
    store.runningVmIds = new Set();
    store.pendingStarts.clear();
    store.snapshotsByVm.clear();
    store.snapshotsLoadedForVm.clear();
    store.machineCapabilityStatusByVm.clear();
    store.pendingConfigurationSaveCount = 0;
    store.pendingConfigurationSaveWaiters = [];
    store.hooks.loadVms = vi.fn(async () => []);
    store.hooks.render = vi.fn();
  });

  afterEach(() => {
    store.isSettingsWindow = false;
    store.isAssistantWindow = false;
    store.selectedVmId = null;
    store.vms = [];
    store.runningVmIds = new Set();
    store.pendingStarts.clear();
    store.snapshotsByVm.clear();
    store.snapshotsLoadedForVm.clear();
    store.machineCapabilityStatusByVm.clear();
    store.pendingConfigurationSaveCount = 0;
    store.pendingConfigurationSaveWaiters = [];
  });

  it("clamps pendingConfigurationSaveCount at zero in finishConfigurationSave", () => {
    store.pendingConfigurationSaveCount = 0;
    finishConfigurationSave();
    expect(store.pendingConfigurationSaveCount).toBe(0);
  });

  it("tracks configuration saves in handleSettingsAction without double-counting printer-dir actions", async () => {
    expect(TRACKED_CONFIGURATION_SAVE_ACTIONS.has("pick-setting-cd")).toBe(true);
    expect(TRACKED_CONFIGURATION_SAVE_ACTIONS.has("clear-setting-rom-override")).toBe(true);
    expect(TRACKED_CONFIGURATION_SAVE_ACTIONS.has("pick-setting-printer-dir")).toBe(false);
    expect(TRACKED_CONFIGURATION_SAVE_ACTIONS.has("reset-setting-printer-dir")).toBe(false);

    let releaseInvoke!: () => void;
    invokeMock.mockImplementation((cmd: string) => {
      if (cmd === "set_newworld_rom_override") {
        return new Promise<void>((resolve) => { releaseInvoke = resolve; });
      }
      return Promise.resolve(null);
    });

    const target = { dataset: {} } as unknown as HTMLElement;
    const actionPromise = handleSettingsAction("clear-setting-rom-override", target, "mac-1");

    expect(store.pendingConfigurationSaveCount).toBe(1);
    let waiterResolved = false;
    const waitPromise = waitForConfigurationSaves().then(() => { waiterResolved = true; });
    await Promise.resolve();
    expect(waiterResolved).toBe(false);

    releaseInvoke();
    expect(await actionPromise).toBe(true);
    await waitPromise;
    expect(waiterResolved).toBe(true);
    expect(store.pendingConfigurationSaveCount).toBe(0);
  });

  it("catches pick-setting-cd invoke failures, shows an error toast, and releases save tracking", async () => {
    pickFileMock.mockResolvedValue("/tmp/MacOS9.iso");
    invokeMock.mockRejectedValueOnce(new Error("disk is read-only"));

    const target = { dataset: {} } as unknown as HTMLElement;
    const handled = await handleSettingsAction("pick-setting-cd", target, "mac-1");

    expect(handled).toBe(true);
    expect(store.pendingConfigurationSaveCount).toBe(0);
    expect(showToastMock).toHaveBeenCalledWith(
      expect.stringContaining("disk is read-only"),
      "error",
      6000,
    );
  });

  it("delegates openAppSettingsWindow to main via emitTo when invoked from configuration-*", async () => {
    store.isSettingsWindow = true;
    await openAppSettingsWindow();

    expect(emitToMock).toHaveBeenCalledWith("main", OPEN_APP_SETTINGS_EVENT);
    expect(webviewCtorMock).not.toHaveBeenCalled();
  });

  it("enforces running, suspended-snapshot, and saved-snapshot guards when toggling machine_capability", async () => {
    const vm: VmProfile = {
      id: "mac-1",
      name: "OS 9 Mac",
      rom_path: "",
      ram_mb: 256,
      disk_paths: ["/tmp/mac-1/system.dsk"],
      cd_path: "",
      screen: "win/800/600",
      machine_target: "newworld",
      ati_graphics: true,
      machine_capability: null,
    };
    const makeSnap = (name: string): SnapshotSummary => ({
      id: "snap-1",
      name,
      path: "/tmp/mac-1/snapshots/snap-1",
      snapshotUuid: "uuid-1",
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
    });
    store.vms = [vm];

    // Running or starting refuses without invoking backend update_vm_setting.
    store.runningVmIds = new Set(["mac-1"]);
    await applyMachineCapabilitySetting({ value: "enhanced" } as HTMLSelectElement, "mac-1");
    expect(invokeMock).not.toHaveBeenCalledWith("update_vm_setting", expect.anything());
    store.runningVmIds = new Set();

    // Suspended snapshot refuses pre-toggle.
    store.snapshotsByVm.set("mac-1", [makeSnap("Suspended")]);
    store.snapshotsLoadedForVm.add("mac-1");
    await applyMachineCapabilitySetting({ value: "enhanced" } as HTMLSelectElement, "mac-1");
    expect(invokeMock).not.toHaveBeenCalledWith("update_vm_setting", expect.anything());
    expect(showToastMock).toHaveBeenCalledWith(
      expect.stringContaining("Suspended"),
      "error",
      8000,
    );

    // Non-suspended snapshot requires confirmation; declining keeps original setting.
    store.snapshotsByVm.set("mac-1", [makeSnap("Before Upgrade")]);
    askConfirmMock.mockResolvedValueOnce(false);
    await applyMachineCapabilitySetting({ value: "enhanced" } as HTMLSelectElement, "mac-1");
    expect(askConfirmMock).toHaveBeenCalledTimes(1);
    expect(invokeMock).not.toHaveBeenCalledWith("update_vm_setting", expect.anything());

    // Confirming persists machine_capability without deleting snapshots.
    askConfirmMock.mockResolvedValueOnce(true);
    invokeMock.mockResolvedValue(null);
    await applyMachineCapabilitySetting({ value: "enhanced" } as HTMLSelectElement, "mac-1");
    expect(invokeMock).toHaveBeenCalledWith("update_vm_setting", {
      id: "mac-1",
      key: "machine_capability",
      value: "enhanced",
    });
    expect(invokeMock).not.toHaveBeenCalledWith("delete_vm_snapshot", expect.anything());
  });
});

import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const {
  invokeMock,
  emitMock,
  emitToMock,
  pickFileMock,
  showToastMock,
  webviewCtorMock,
  webviewGetByLabelMock,
} = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  emitToMock: vi.fn(async () => {}),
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

vi.mock("../shared/toast.ts", () => ({
  showToast: showToastMock,
}));

vi.mock("../settings/prefs-cache.ts", () => ({
  getPref: () => "",
  loadVmPrefs: vi.fn(async () => {}),
  prefsLoadedFor: () => null,
  setPrefsLoadedFor: vi.fn(),
}));

import { store } from "../state/app-store.ts";
import { OPEN_APP_SETTINGS_EVENT, openAppSettingsWindow } from "./app-settings.ts";
import {
  TRACKED_CONFIGURATION_SAVE_ACTIONS,
  finishConfigurationSave,
  handleSettingsAction,
  waitForConfigurationSaves,
} from "./mac-settings.ts";

describe("mac-settings save tracking and error handling", () => {
  beforeEach(() => {
    invokeMock.mockReset();
    emitMock.mockClear();
    emitToMock.mockClear();
    pickFileMock.mockReset();
    showToastMock.mockClear();
    webviewCtorMock.mockClear();
    webviewGetByLabelMock.mockReset();
    webviewGetByLabelMock.mockResolvedValue(null);

    store.isSettingsWindow = true;
    store.isAssistantWindow = false;
    store.selectedVmId = "mac-1";
    store.pendingConfigurationSaveCount = 0;
    store.pendingConfigurationSaveWaiters = [];
    store.hooks.loadVms = vi.fn(async () => []);
    store.hooks.render = vi.fn();
  });

  afterEach(() => {
    store.isSettingsWindow = false;
    store.isAssistantWindow = false;
    store.selectedVmId = null;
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
});

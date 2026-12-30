import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const {
  invokeMock,
  emitMock,
  emitToMock,
  askConfirmMock,
  openModalMock,
  showToastMock,
} = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  emitToMock: vi.fn(async () => {}),
  askConfirmMock: vi.fn(async () => true),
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

vi.mock("../settings/prefs-cache.ts", async (importOriginal) => {
  const actual = await importOriginal<typeof import("../settings/prefs-cache.ts")>();
  return {
    ...actual,
    getPref: vi.fn(() => ""),
    getPrefs: vi.fn(() => []),
    prefsLoadedFor: vi.fn(() => null),
  };
});

import type { VmProfile } from "../shared/ipc-types.ts";
import { store } from "../state/app-store.ts";
import { handleLibraryAction } from "./library-actions.ts";
import { renderDetailPane, renderVmRow } from "./library-view.ts";
import { renderMacAutomationPage } from "../settings/automation-page.ts";
import { renderHardwarePage } from "../settings/hardware-pages.ts";
import { renderSettingsSectionContent, type SettingsRenderContext } from "../settings/sections.ts";

function makeMac(overrides: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "mac-1",
    name: "Mac OS 9.2.2",
    rom_path: "",
    ram_mb: 256,
    disk_paths: ["/tmp/mac-1/system.dsk"],
    cd_path: "",
    screen: "win/1024/768",
    machine_target: "newworld",
    ati_graphics: true,
    ...overrides,
  };
}

const settingsContext: SettingsRenderContext = {
  developerTools: false,
  mediaCheck: null,
  backups: new Map(),
  debugEnvVars: () => ({}),
  discLabelFor: (path) => path,
  writableVolumes: null,
};

describe("Spare Mac UI and Settings integration", () => {
  beforeEach(() => {
    invokeMock.mockReset();
    invokeMock.mockResolvedValue(null);
    askConfirmMock.mockReset();
    askConfirmMock.mockResolvedValue(true);
    openModalMock.mockReset();
    openModalMock.mockResolvedValue(true);
    showToastMock.mockClear();

    store.isSettingsWindow = false;
    store.isAssistantWindow = false;
    store.currentView = "library";
    store.vms = [makeMac()];
    store.runningVmIds = new Set();
    store.selectedVmId = "mac-1";
    store.snapshotBusyByVm.clear();
    store.snapshotsByVm.clear();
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
    vi.unstubAllGlobals();
  });

  it("renders Spare Mac badge, no-sandbox disclaimer, and Discard Spare action", () => {
    const spare = makeMac({
      id: "spare-1",
      name: "Mac OS 9.2.2 (Spare)",
      disposable: true,
      spare_source_id: "mac-1",
    });
    store.vms = [makeMac(), spare];
    store.selectedVmId = "spare-1";

    const rowHtml = renderVmRow(spare);
    expect(rowHtml).toContain("Spare");
    expect(rowHtml).toContain("Disposable copy");

    const detailHtml = renderDetailPane();
    expect(detailHtml).toContain("disposable copy");
    expect(detailHtml.toLowerCase()).toContain("not a security sandbox");
    expect(detailHtml).toContain('data-action="discard-spare"');
    expect(detailHtml).toContain("Discard Spare");
  });

  it("prompts before discarding a changed Spare Mac and keeps copy if cancelled", async () => {
    const spare = makeMac({
      id: "spare-1",
      name: "Mac OS 9.2.2 (Spare)",
      disposable: true,
      spare_source_id: "mac-1",
    });
    store.vms = [spare];
    store.selectedVmId = "spare-1";

    // Changed copy + cancelled confirmation => never calls discard_spare_mac(confirmed=true).
    askConfirmMock.mockResolvedValueOnce(false);
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "spare_mac_has_changes") return true;
      if (cmd === "list_vms") return [spare];
      if (cmd === "library_load_error") return null;
      return null;
    });

    const target = { dataset: {} } as unknown as HTMLElement;
    await handleLibraryAction("discard-spare", target, "spare-1", vi.fn());
    expect(askConfirmMock).toHaveBeenCalledTimes(1);
    expect(invokeMock).not.toHaveBeenCalledWith(
      "discard_spare_mac",
      expect.anything(),
    );

    // Changed copy + confirmed => discards with confirmed=true.
    invokeMock.mockClear();
    askConfirmMock.mockClear();
    askConfirmMock.mockResolvedValueOnce(true);
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "spare_mac_has_changes") return true;
      if (cmd === "discard_spare_mac") return true;
      if (cmd === "list_vms") return [];
      if (cmd === "library_load_error") return null;
      return null;
    });

    await handleLibraryAction("discard-spare", target, "spare-1", vi.fn());
    expect(askConfirmMock).toHaveBeenCalledTimes(1);
    expect(invokeMock).toHaveBeenCalledWith("discard_spare_mac", {
      id: "spare-1",
      confirmed: true,
    });
  });

  it("discards an unchanged Spare Mac cleanly and invokes create_spare_mac", async () => {
    const source = makeMac({ id: "mac-1", name: "Source Mac" });
    const spare = makeMac({
      id: "spare-2",
      name: "Source Mac (Spare)",
      disposable: true,
      spare_source_id: "mac-1",
    });
    store.vms = [source];
    store.selectedVmId = "mac-1";

    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "create_spare_mac") return spare;
      if (cmd === "list_vms") return [source, spare];
      if (cmd === "library_load_error") return null;
      if (cmd === "spare_mac_has_changes") return false;
      if (cmd === "discard_spare_mac") return true;
      return null;
    });

    const target = { dataset: {} } as unknown as HTMLElement;
    await handleLibraryAction("create-spare", target, "mac-1", vi.fn());
    expect(invokeMock).toHaveBeenCalledWith("create_spare_mac", {
      id: "mac-1",
      newName: "Source Mac (Spare)",
    });
    expect(store.selectedVmId).toBe("spare-2");

    // Unchanged Spare Mac discards without needing confirmation prompt.
    store.vms = [source, spare];
    await handleLibraryAction("discard-spare", target, "spare-2", vi.fn());
    expect(askConfirmMock).not.toHaveBeenCalled();
    expect(invokeMock).toHaveBeenCalledWith("spare_mac_has_changes", { id: "spare-2" });
    expect(invokeMock).toHaveBeenCalledWith("discard_spare_mac", {
      id: "spare-2",
      confirmed: true,
    });
  });

  it("disables host-grant controls in Settings on a disposable Spare Mac", () => {
    const spare = makeMac({
      id: "spare-1",
      name: "Mac OS 9.2.2 (Spare)",
      disposable: true,
      spare_source_id: "mac-1",
    });

    const sharingHtml = renderHardwarePage(spare, false, "shared-folder", settingsContext);
    expect(sharingHtml).toContain("disposable Spare Mac");
    expect(sharingHtml).toContain("Shared Folders and host clipboard sharing stay off");

    const networkSectionHtml = renderSettingsSectionContent(spare, false, "network", settingsContext);
    expect(networkSectionHtml).toContain("Disabled on a disposable Spare Mac.");

    const soundSectionHtml = renderSettingsSectionContent(spare, false, "sound", settingsContext);
    expect(soundSectionHtml).toContain("setting-soundin");
    expect(soundSectionHtml).toContain("setting-camera_enabled");
    expect(soundSectionHtml).toContain("Disabled on a disposable Spare Mac.");
    expect(soundSectionHtml).toContain("disabled");

    const eligibleNormal = makeMac({
      id: "normal-eligible",
      storage_topology: "native-separate-v1",
      newworld_boot_role: "installed",
      os_target: "macos922",
      disposable: false,
    });
    const eligibleContext = { ...settingsContext, unclassicRuntimeAvailable: true };
    expect(renderHardwarePage(eligibleNormal, false, "unclassic", eligibleContext)).toContain(
      'id="setting-unclassic"',
    );
    const eligibleSpare = { ...eligibleNormal, id: "spare-eligible", disposable: true };
    const unclassicHtml = renderHardwarePage(eligibleSpare, false, "unclassic", eligibleContext);
    expect(unclassicHtml).not.toContain('id="setting-unclassic"');

    const automationHtml = renderMacAutomationPage(spare, false, null);
    expect(automationHtml).toContain("Disabled on a disposable Spare Mac.");
    expect(automationHtml).not.toContain('data-setting="allow_mcp_automation"');

    const displayHtml = renderSettingsSectionContent(spare, false, "display", settingsContext);
    expect(displayHtml).toContain('id="setting-seamless" disabled');
    expect(displayHtml).toContain("Seamless mode is disabled on a disposable Spare Mac.");
  });

  it("hides and blocks seamless mode controls for a running Spare Mac", async () => {
    const normal = makeMac({ id: "mac-1", name: "Normal Mac", disposable: false });
    const spare = makeMac({
      id: "spare-1",
      name: "Normal Mac (Spare)",
      disposable: true,
      spare_source_id: "mac-1",
    });
    store.vms = [normal, spare];
    store.runningVmIds = new Set(["mac-1", "spare-1"]);

    store.selectedVmId = "mac-1";
    expect(renderDetailPane()).toContain('data-action="toggle-sdl3-seamless"');

    store.selectedVmId = "spare-1";
    expect(renderDetailPane()).not.toContain('data-action="toggle-sdl3-seamless"');

    const target = { dataset: {} } as unknown as HTMLElement;
    await handleLibraryAction("toggle-sdl3-seamless", target, "spare-1", vi.fn());
    expect(invokeMock).not.toHaveBeenCalledWith("set_vm_seamless", expect.anything());
  });
});

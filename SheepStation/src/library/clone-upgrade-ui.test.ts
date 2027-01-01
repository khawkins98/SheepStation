import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const {
  pickFileMock,
  invokeMock,
  emitMock,
  emitToMock,
  askConfirmMock,
  askTextMock,
  openModalMock,
  showToastMock,
} = vi.hoisted(() => ({
  pickFileMock: vi.fn(),
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  emitToMock: vi.fn(async () => {}),
  askConfirmMock: vi.fn(async () => true),
  askTextMock: vi.fn(async () => null as string | null),
  openModalMock: vi.fn(async () => true),
  showToastMock: vi.fn(),
}));

vi.mock("../shared/pick-file.ts", () => ({ pickFile: pickFileMock }));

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
import { renderWizardStep } from "../wizard/wizard-view.ts";
import { handleWizardAction, validateNewWorldSystemDisk } from "../wizard/wizard-actions.ts";
import { createDefaultWizardState } from "../state/app-store.ts";
import { store } from "../state/app-store.ts";
import { handleFileDrop, handleLibraryAction, isEligibleFaithful922ForCloneUpgrade } from "./library-actions.ts";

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
    pickFileMock.mockReset();
    askConfirmMock.mockReset();
    askConfirmMock.mockResolvedValue(true);
    store.wizardState = { ...createDefaultWizardState(), machineTarget: "newworld", machineCapability: "enhanced", osTarget: "macos922", targetDiskMode: "create", diskPath: "/universal.iso", ramMb: 256 };
    store.wizardBusy = false;
    store.wizardError = "";
    store.upgradeDiscStatusByVm.clear();
    store.pendingStarts.clear();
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
  it("asks for the disk source before the OS and keeps that choice through Back and Legacy", async () => {
    store.wizardStep = 0;
    Object.assign(store.wizardState, { diskPath: "", targetReady: null });
    const act = (action: string, dataset: Record<string, string> = {}) =>
      handleWizardAction(action, { dataset } as HTMLElement);
    const first = renderWizardStep();
    expect(first).toContain("How would you like to create your Mac?");
    expect(first.match(/data-action="target-disk-mode"/g)).toHaveLength(2);
    expect(first).not.toContain('data-action="experience-tier"');
    expect(first).not.toContain('data-action="wizard-back"');
    expect(first).toContain("1 / 5");
    await act("wizard-next");
    expect(renderWizardStep()).toContain("What would you like to install?");
    await act("wizard-next");
    expect(renderWizardStep()).toContain("2 / 5");
    await act("wizard-back");
    await act("target-disk-mode", { mode: "existing" });
    await act("wizard-next");
    expect(renderWizardStep()).toContain("How would you like to use your disk?");
    expect(renderWizardStep()).toContain("Upgrade a copy");
    expect(renderWizardStep()).not.toContain('data-action="target-disk-mode"');
    await act("experience-tier", { target: "oldworld", capability: "faithful" });
    expect(store.wizardState.diskMode).toBe("existing");
    await act("wizard-back");
    expect(renderWizardStep()).toMatch(/data-mode="existing" role="radio" aria-checked="true"/);
    await act("wizard-next");
    invokeMock.mockResolvedValue({ available: true, romPath: "", detail: "" });
    await act("experience-tier", { target: "newworld", capability: "faithful" });
    await act("wizard-next");
    expect(renderWizardStep()).toContain("Choose an Existing System Disk");
    expect(renderWizardStep()).not.toContain('data-action="pick-cd"');
    await act("wizard-back");
    await act("experience-tier", { target: "newworld", capability: "enhanced" });
    await act("wizard-next");
    expect(renderWizardStep()).toContain('data-action="pick-cd"');
    expect(renderWizardStep()).toContain("3 / 5");
  });

  async function switchToLegacyMedia(): Promise<void> {
    const act = (action: string, dataset: Record<string, string> = {}) =>
      handleWizardAction(action, { dataset } as HTMLElement);
    await act("wizard-back");
    await act("experience-tier", { target: "oldworld", capability: "faithful" });
    await act("wizard-next");
    store.wizardState.romPath = "/legacy.rom";
    await act("wizard-next");
    expect(store.wizardStep).toBe(2);
  }

  it("keeps a new Legacy disk after dropping a disk image instead of the install CD", async () => {
    store.currentView = "wizard";
    store.wizardStep = 2;
    await switchToLegacyMedia();
    await handleFileDrop(["/original.img"]);
    expect(store.wizardState.diskMode).toBe("create");
    expect(store.wizardState.diskPath).toBe("");
    expect(renderWizardStep()).toContain('disabled aria-describedby="wizard-needs-install-media"');
    await handleFileDrop(["/installer.cdr"]);
    invokeMock.mockResolvedValueOnce(makeEligibleMac());
    await handleWizardAction("wizard-create-only", { dataset: {} } as HTMLElement);
    expect(invokeMock).toHaveBeenCalledWith("create_vm", {
      request: expect.objectContaining({ diskMode: "create", diskPath: "", cdPath: "/installer.cdr" }),
    });
  });

  it("accepts a Legacy disk in place when the existing disk method was selected", async () => {
    store.currentView = "wizard";
    store.wizardStep = 2;
    store.wizardState.targetDiskMode = "existing";
    await switchToLegacyMedia();
    await handleFileDrop(["/original.img"]);
    expect(store.wizardState.diskMode).toBe("existing");
    expect(store.wizardState.diskPath).toBe("/original.img");
  });

  it("never redirects a queued copy import to an in-place Legacy disk", async () => {
    store.currentView = "wizard";
    store.wizardStep = 2;
    store.wizardState.targetDiskMode = "existing";
    let finish!: (value: unknown) => void;
    invokeMock.mockImplementationOnce(() => new Promise((resolve) => { finish = resolve; }));
    const first = handleFileDrop(["/first.dsk"]);
    await vi.waitFor(() => expect(invokeMock).toHaveBeenCalledWith("preflight_newworld_system_disk", expect.anything()));
    const queued = handleFileDrop(["/original.img"]);
    await switchToLegacyMedia();
    finish({ canCompleteSafely: true });
    await Promise.all([first, queued]);
    expect(store.wizardState.diskMode).toBe("existing");
    expect(store.wizardState.diskPath).toBe("");
    expect(store.wizardState.importPlan).toBeNull();
    expect(showToastMock).not.toHaveBeenCalledWith("New World system disk dropped", "info");
  });

  it("never validates a remembered install CD as an empty import after a ROM change", async () => {
    const button = { dataset: { mode: "existing" } } as unknown as HTMLElement;
    await handleWizardAction("target-disk-mode", button);
    await handleWizardAction("clear-rom-override", button);
    expect(store.wizardState.diskPath).toBe("/universal.iso");
    expect(store.wizardState.mediaReady).toBeNull();
    expect(store.wizardState.importPlan).toBeNull();
    expect(invokeMock).not.toHaveBeenCalledWith("preflight_newworld_media", expect.anything());
  });

  it("ignores an installer picker returning after the user chose an existing disk", async () => {
    let finish!: (path: string) => void;
    pickFileMock.mockImplementationOnce(() => new Promise((resolve) => { finish = resolve; }));
    const button = { dataset: { mode: "existing" } } as unknown as HTMLElement;
    const pending = handleWizardAction("pick-disk", button);
    await handleWizardAction("target-disk-mode", button);
    finish("/other.iso");
    await pending;
    expect(store.wizardState.diskPath).toBe("/universal.iso");
    expect(store.wizardState.mediaReady).toBeNull();
    expect(invokeMock).not.toHaveBeenCalled();
  });

  it("creates fresh setup with the explicit CD and no forced Guest Tools", async () => {
    invokeMock.mockImplementation(async (cmd) => cmd === "create_vm" ? makeEligibleMac() : []);
    await handleWizardAction("wizard-create-only", { dataset: {} } as HTMLElement);
    const request = invokeMock.mock.calls.find(([cmd]) => cmd === "create_vm")![1].request;
    expect(request.os93Installer).toBe("/universal.iso");
    expect(request).not.toHaveProperty("stageGuestTools");
  });

  it("copies an existing disk and sends its separately selected CD only after confirmation", async () => {
    Object.assign(store.wizardState, { targetDiskMode: "existing", targetDiskPath: "/original.dsk", cdPath: "/separate.iso", importPlan: { canCompleteSafely: true, diskName: "Original", volume: "My HD", logicalBytes: 1024, worstCaseAdditionalBytes: 1024, safetyHeadroomBytes: 0, availableBytes: 10000 } });
    askConfirmMock.mockResolvedValueOnce(false);
    await handleWizardAction("wizard-create-only", { dataset: {} } as HTMLElement);
    expect(invokeMock).not.toHaveBeenCalledWith("create_vm", expect.anything());
    invokeMock.mockImplementation(async (cmd) => cmd === "create_vm" ? makeEligibleMac() : []);
    await handleWizardAction("wizard-create-only", { dataset: {} } as HTMLElement);
    const request = invokeMock.mock.calls.find(([cmd]) => cmd === "create_vm")![1].request;
    expect(request).toMatchObject({ targetDiskPath: "/original.dsk", confirmedFullCopy: true, os93Installer: "/separate.iso", cdPath: "" });
  });

  it("rejects missing import CD and stale disk preflight", async () => {
    store.wizardState.targetDiskMode = "existing";
    await handleWizardAction("wizard-create-only", { dataset: {} } as HTMLElement);
    expect(store.wizardError).toContain("universal");
    expect(invokeMock).not.toHaveBeenCalledWith("create_vm", expect.anything());
    let resolve!: (value: unknown) => void;
    invokeMock.mockImplementation(() => new Promise((done) => { resolve = done; }));
    store.wizardState.targetDiskPath = "/first.dsk";
    const check = validateNewWorldSystemDisk("/first.dsk");
    store.wizardState.targetDiskPath = "/second.dsk";
    resolve({ canCompleteSafely: true });
    await check;
    expect(store.wizardState.importPlan).toBeNull();
    expect(store.wizardState.mediaReady).toBeNull();
  });

  it("ignores a CD picker result after switching to Faithful and never sends stale 9.3 intent", async () => {
    let resolve!: (path: string) => void;
    pickFileMock.mockImplementationOnce(() => new Promise((done) => { resolve = done; }));
    const pick = handleWizardAction("pick-cd", { dataset: {} } as HTMLElement);
    store.wizardState.machineCapability = "faithful";
    resolve("/late.iso");
    await pick;
    expect(store.wizardState.cdPath).toBe("");
    store.wizardState.cdPath = "/stale.iso";
    invokeMock.mockImplementation(async (cmd) => cmd === "create_vm" ? makeEligibleMac() : []);
    await handleWizardAction("wizard-create-only", { dataset: {} } as HTMLElement);
    expect(invokeMock.mock.calls.find(([cmd]) => cmd === "create_vm")![1].request).toMatchObject({ os93Installer: null, cdPath: "" });
  });

  it("cancels Library retry before writes and rejects targets launched while the picker was open", async () => {
    store.vms = [makeEligibleMac({ machine_capability: "enhanced", os93_setup: "incomplete" })];
    pickFileMock.mockResolvedValueOnce("/retry.iso");
    askConfirmMock.mockResolvedValueOnce(false);
    await handleLibraryAction("begin-os93-setup", { dataset: {} } as HTMLElement, "mac-922", vi.fn());
    expect(askConfirmMock).toHaveBeenCalledWith(expect.objectContaining({ body: expect.stringContaining("Classic 9.2.2") }));
    expect(askConfirmMock).toHaveBeenCalledWith(expect.objectContaining({ body: expect.stringContaining("no uninstall") }));
    expect(invokeMock).not.toHaveBeenCalledWith("begin_os93_setup", expect.anything());
    let resolve!: (path: string) => void;
    pickFileMock.mockImplementationOnce(() => new Promise((done) => { resolve = done; }));
    const retry = handleLibraryAction("begin-os93-setup", { dataset: {} } as HTMLElement, "mac-922", vi.fn());
    store.runningVmIds.add("mac-922");
    resolve("/retry.iso");
    await retry;
    expect(invokeMock).not.toHaveBeenCalledWith("begin_os93_setup", expect.anything());
  });

  it("reports Library preparation failure without launching", async () => {
    const vm = makeEligibleMac({ machine_capability: "enhanced", os93_setup: "incomplete" });
    store.vms = [vm];
    store.snapshotsLoadedForVm.add(vm.id);
    pickFileMock.mockResolvedValue("/retry.iso");
    invokeMock.mockImplementation(async (cmd) => {
      if (cmd === "begin_os93_setup") throw new Error("Media changed");
      return [];
    });
    await handleLibraryAction("begin-os93-setup", { dataset: {} } as HTMLElement, vm.id, vi.fn());
    expect(invokeMock).toHaveBeenCalledWith("begin_os93_setup", { id: vm.id, installerPath: "/retry.iso" });
    expect(invokeMock).not.toHaveBeenCalledWith("launch_vm", expect.anything());
    expect(showToastMock).toHaveBeenCalledWith(expect.stringContaining("Media changed"), "error", 12000);
  });

  it("does not create an import if its source changes during Copy Disk confirmation", async () => {
    Object.assign(store.wizardState, { targetDiskMode: "existing", targetDiskPath: "/reviewed.dsk", cdPath: "/cd.iso", importPlan: { canCompleteSafely: true, diskName: "Reviewed", volume: "HD", logicalBytes: 1024, worstCaseAdditionalBytes: 1024, safetyHeadroomBytes: 0, availableBytes: 10000 } });
    askConfirmMock.mockImplementationOnce(async () => {
      store.wizardState.targetDiskPath = "/changed.dsk";
      return true;
    });
    await handleWizardAction("wizard-create-only", { dataset: {} } as HTMLElement);
    expect(invokeMock).not.toHaveBeenCalledWith("create_vm", expect.anything());
    expect(store.wizardError).toContain("Review your disk and CD choices");
  });

  it("keeps Faithful Library Macs out of setup and drops confirmation after a verified receipt arrives", async () => {
    await handleLibraryAction("begin-os93-setup", { dataset: {} } as HTMLElement, "mac-922", vi.fn());
    expect(pickFileMock).not.toHaveBeenCalled();
    store.vms = [makeEligibleMac({ machine_capability: "enhanced", os93_setup: "incomplete" })];
    pickFileMock.mockResolvedValue("/cd.iso");
    askConfirmMock.mockImplementationOnce(async () => {
      store.upgradeDiscStatusByVm.set("mac-922", { alreadyUpgraded: true } as import("../shared/ipc-types.ts").UpgradeDiscStatus);
      return true;
    });
    await handleLibraryAction("begin-os93-setup", { dataset: {} } as HTMLElement, "mac-922", vi.fn());
    expect(invokeMock).not.toHaveBeenCalledWith("begin_os93_setup", expect.anything());
  });

  it("begins a retry before invoking normal launch", async () => {
    const vm = makeEligibleMac({ machine_capability: "enhanced", os93_setup: "incomplete" });
    store.vms = [vm];
    store.snapshotsLoadedForVm.add(vm.id);
    pickFileMock.mockResolvedValue("/retry.iso");
    invokeMock.mockImplementation(async (cmd) => {
      if (cmd === "begin_os93_setup") return { ...vm, os93_setup: "pending" };
      if (cmd === "list_vms") return [vm];
      // Stop at the launch boundary: this unit never opens a guest or console window.
      if (cmd === "launch_vm") throw new Error("Unit launch boundary");
      return [];
    });
    await handleLibraryAction("begin-os93-setup", { dataset: {} } as HTMLElement, vm.id, vi.fn());
    const commands = invokeMock.mock.calls.map(([cmd]) => cmd);
    expect(commands).toContain("launch_vm");
    expect(commands.indexOf("begin_os93_setup")).toBeLessThan(commands.indexOf("launch_vm"));
    expect(invokeMock).not.toHaveBeenCalledWith("install_bundled_os93_upgrade", expect.anything());
  });

  it("continues a pending installer through normal launch without preparing it again", async () => {
    const vm = makeEligibleMac({ machine_capability: "enhanced", os93_setup: "pending", newworld_boot_role: "installer" });
    store.vms = [vm];
    store.snapshotsLoadedForVm.add(vm.id);
    invokeMock.mockImplementation(async (cmd) => {
      if (cmd === "list_vms") return [vm];
      if (cmd === "launch_vm") throw new Error("Unit launch boundary");
      return [];
    });
    await handleLibraryAction("launch", { dataset: {} } as HTMLElement, vm.id, vi.fn());
    expect(invokeMock).toHaveBeenCalledWith("launch_vm", expect.objectContaining({ id: vm.id }));
    expect(invokeMock).not.toHaveBeenCalledWith("begin_os93_setup", expect.anything());
    expect(invokeMock).not.toHaveBeenCalledWith("install_bundled_os93_upgrade", expect.anything());
    expect(pickFileMock).not.toHaveBeenCalled();
  });

  it("retains a chosen import CD when disk preflight finishes while its picker is open", async () => {
    store.wizardState.targetDiskMode = "existing";
    let resolve!: (path: string) => void;
    pickFileMock.mockImplementationOnce(() => new Promise((done) => { resolve = done; }));
    const pick = handleWizardAction("pick-cd", { dataset: {} } as HTMLElement);
    store.wizardState.mediaReady = true;
    store.wizardState.mediaDetail = "Ready to copy";
    resolve("/apple.cdr");
    await pick;
    expect(store.wizardState.cdPath).toBe("/apple.cdr");
  });

  it("drops setup confirmation if the target disk or name changes", async () => {
    const vm = makeEligibleMac({ machine_capability: "enhanced", os93_setup: "incomplete", system_disk: "/old.dsk" });
    store.vms = [vm];
    pickFileMock.mockResolvedValue("/apple.cdr");
    askConfirmMock.mockImplementationOnce(async () => {
      vm.system_disk = "/restored.dsk";
      return true;
    });
    await handleLibraryAction("begin-os93-setup", { dataset: {} } as HTMLElement, vm.id, vi.fn());
    expect(askConfirmMock).toHaveBeenCalledWith(expect.objectContaining({ body: expect.stringContaining("old.dsk") }));
    expect(askConfirmMock).toHaveBeenCalledWith(expect.objectContaining({ body: expect.stringContaining("/apple.cdr") }));
    expect(invokeMock).not.toHaveBeenCalledWith("begin_os93_setup", expect.anything());
  });

  it("accepts an imported setup CD drop and refuses legacy completion or normal optical swaps", async () => {
    store.currentView = "wizard";
    store.wizardStep = 2;
    store.wizardState.targetDiskMode = "existing";
    await handleFileDrop(["/apple.cdr"]);
    expect(store.wizardState.cdPath).toBe("/apple.cdr");
    store.currentView = "library";
    const vm = makeEligibleMac({ machine_capability: "enhanced", os93_setup: "checking", newworld_boot_role: "installed" });
    store.vms = [vm];
    for (const action of ["mark-installed", "boot-installer-again", "locate-native-installer", "insert-runtime-optical", "eject-runtime-optical"]) {
      await handleLibraryAction(action, { dataset: {} } as HTMLElement, vm.id, vi.fn());
    }
    expect(invokeMock).not.toHaveBeenCalled();
    expect(pickFileMock).not.toHaveBeenCalled();
  });

  it.each([false, true])("allows normal eject for installed incomplete setup (running=%s)", async (running) => {
    const vm = makeEligibleMac({ os93_setup: "incomplete", newworld_boot_role: "installed", runtime_optical_media: "/saved.iso" });
    store.vms = [vm];
    if (running) store.runningVmIds.add(vm.id);
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "get_vm_launch_times") return { [vm.id]: { runId: 123 } };
      if (cmd === "list_vms") return [vm];
      return undefined;
    });
    await handleLibraryAction("eject-runtime-optical", { dataset: {} } as HTMLElement, vm.id, vi.fn());
    expect(invokeMock).toHaveBeenCalledWith("eject_runtime_optical", { id: vm.id, expectedPath: "/saved.iso", expectedRunId: running ? 123 : undefined });
    // Setup completion and boot-target protections still apply to this disk.
    invokeMock.mockClear();
    for (const action of ["mark-installed", "boot-installer-again", "locate-native-installer"]) {
      await handleLibraryAction(action, { dataset: {} } as HTMLElement, vm.id, vi.fn());
    }
    expect(invokeMock).not.toHaveBeenCalled();
  });

});

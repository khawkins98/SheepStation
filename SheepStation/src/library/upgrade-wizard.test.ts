import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const {
  invokeMock,
  emitMock,
  askConfirmMock,
  askTextMock,
  openModalMock,
  showToastMock,
} = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  askConfirmMock: vi.fn(async () => true),
  askTextMock: vi.fn(async () => null as string | null),
  openModalMock: vi.fn(),
  showToastMock: vi.fn(),
}));

vi.mock("@tauri-apps/api/core", () => ({
  invoke: invokeMock,
}));

vi.mock("@tauri-apps/api/event", () => ({
  emit: emitMock,
  emitTo: vi.fn(async () => {}),
}));

vi.mock("@tauri-apps/api/window", () => ({
  getCurrentWindow: () => ({
    close: vi.fn(async () => {}),
    show: vi.fn(async () => {}),
    unminimize: vi.fn(async () => {}),
    setFocus: vi.fn(async () => {}),
  }),
}));

vi.mock("@tauri-apps/api/webviewWindow", () => ({
  WebviewWindow: class {
    static getByLabel = vi.fn(async () => null);
  },
}));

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

import type { UpgradeDiscStatus, VmProfile } from "../shared/ipc-types.ts";
import { renderMachineCapabilityControl } from "../settings/machine-capability.ts";
import { store } from "../state/app-store.ts";
import { renderWizardStep } from "../wizard/wizard-view.ts";
import { handleLibraryAction, runningPoller } from "./library-actions.ts";
import { renderDetailPane, renderVmRow } from "./library-view.ts";
import {
  clearUpgradeDiscStatusCache,
  defaultSelectedPackageIds,
  isValidUpgradeDiscStatus,
  refreshUpgradeDiscStatus,
  renderUpgradeWizardStep,
  showUpgradeWizardModal,
  upgradeWizardPackageGroups,
} from "./upgrade-wizard.ts";

function makeMac(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "mac-922",
    name: "My Power Mac",
    rom_path: "",
    ram_mb: 256,
    disk_paths: ["/tmp/mac-922/system.dsk"],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    ati_graphics: true,
    storage_topology: "native-separate-v1",
    newworld_boot_role: "installed",
    os_target: "macos922",
    os_version: "Mac OS 9.2.2",
    machine_capability: "enhanced",
    ...over,
  };
}

function makeStatus(over: Partial<UpgradeDiscStatus> = {}): UpgradeDiscStatus {
  return {
    bundledAvailable: true,
    unavailableReason: null,
    discId: "org.sheepstation.upgrade-disc",
    discVersion: "9.3.0-beta.1",
    targetOsVersion: "9.3 Beta 1",
    catalogSha256: "a".repeat(64),
    currentOsVersion: "9.2.2",
    alreadyUpgraded: false,
    eligible: true,
    ineligibleReason: null,
    readMeText: "SheepStation OS 9.3 Beta 1 Upgrade Disc\nPreserves all user files.",
    guestToolsDiscVersion: 16,
    guestToolsAvailable: true,
    guestToolsStagedOnNextBoot: false,
    packages: [
      {
        packageId: "org.sheepstation.os",
        title: "OS 9.3 Core",
        description: "Adds the SheepStation OS 9.3 Beta 1 startup splash screen and Read Me.",
        category: "os_core",
        version: "9.3.0-beta.1",
        kind: "os_upgrade",
        defaultSelected: true,
        installed: false,
        installedVersion: null,
      },
      {
        packageId: "org.sheepstation.sheepbatchimage",
        title: "SheepBatchImage (Native Rust)",
        description: "Native no_std PowerPC batch image processor from SheepStation-Apps.",
        category: "native_rust_app",
        version: "1.0.0",
        kind: "app",
        defaultSelected: true,
        installed: false,
        installedVersion: null,
      },
    ],
    ...over,
  };
}

interface FakeEl {
  tagName: string;
  id: string;
  innerHTML: string;
  checked: boolean;
  disabled: boolean;
  dataset: Record<string, string>;
  listeners: Record<string, Array<(ev: unknown) => void>>;
  addEventListener: (ev: string, fn: (ev: unknown) => void) => void;
  click: () => void;
  change: (checked: boolean) => void;
}

function makeFakeEl(tagName: string, attrs: Partial<FakeEl> = {}): FakeEl {
  const el: FakeEl = {
    tagName,
    id: attrs.id ?? "",
    innerHTML: "",
    checked: attrs.checked ?? false,
    disabled: attrs.disabled ?? false,
    dataset: attrs.dataset ?? {},
    listeners: {},
    addEventListener(ev, fn) {
      this.listeners[ev] ??= [];
      this.listeners[ev].push(fn);
    },
    click() {
      if (this.disabled) return;
      for (const fn of this.listeners.click ?? []) fn({});
    },
    change(checked) {
      this.checked = checked;
      for (const fn of this.listeners.change ?? []) fn({});
    },
  };
  return el;
}

function parseFakeWizardDom(html: string): {
  elements: Map<string, FakeEl>;
  packages: FakeEl[];
  cancels: FakeEl[];
} {
  const elements = new Map<string, FakeEl>();
  const packages: FakeEl[] = [];
  const cancels: FakeEl[] = [];

  for (const m of html.matchAll(/<button\b([^>]*)>/g)) {
    const attrs = m[1];
    const modal = attrs.match(/data-modal="([^"]+)"/)?.[1];
    if (!modal) continue;
    const el = makeFakeEl("BUTTON", { disabled: /\bdisabled\b/.test(attrs) });
    if (modal === "cancel") cancels.push(el);
    else elements.set(`[data-modal="${modal}"]`, el);
  }
  for (const m of html.matchAll(/<input\b([^>]*)>/g)) {
    const attrs = m[1];
    const id = attrs.match(/id="([^"]+)"/)?.[1] ?? "";
    const pkg = attrs.match(/data-upgrade-package="([^"]+)"/)?.[1];
    const el = makeFakeEl("INPUT", {
      id,
      checked: /\bchecked\b/.test(attrs),
      disabled: /\bdisabled\b/.test(attrs),
      dataset: pkg ? { upgradePackage: pkg } : {},
    });
    if (id) elements.set(`#${id}`, el);
    if (pkg) packages.push(el);
  }
  const plan = html.match(/data-upgrade-plan[^>]*>([\s\S]*?)<\/div>/);
  if (plan) {
    const el = makeFakeEl("DIV");
    el.innerHTML = plan[1];
    elements.set("[data-upgrade-plan]", el);
  }
  return { elements, packages, cancels };
}

const mountWizard = (
  drive: (dom: {
    html: () => string;
    plan: () => string;
    installEnabled: () => boolean;
    click: (selector: string) => void;
    clickCancel: () => void;
    changeCheckbox: (selector: string, checked: boolean) => void;
  }) => Promise<void> | void,
) => {
  openModalMock.mockImplementationOnce(async (opts: {
    id: string;
    panelClass?: string;
    cancelValue: string;
    busy: () => unknown;
    wire: (shell: unknown) => unknown;
  }) => {
    expect(opts.id).toBe("install-os93-upgrade-modal");
    expect(opts.panelClass).toContain("upgrade-wizard-panel");
    let parsed = parseFakeWizardDom("");
    const root = {
      _html: "",
      set innerHTML(val: string) {
        this._html = val;
        parsed = parseFakeWizardDom(val);
      },
      get innerHTML() {
        return this._html;
      },
      querySelector<E>(selector: string): E | null {
        if (selector === ".upgrade-wizard__readme") return null;
        return (parsed.elements.get(selector) ?? null) as unknown as E | null;
      },
      querySelectorAll<E>(selector: string): E[] {
        if (selector === '[data-modal="cancel"]') return parsed.cancels as unknown as E[];
        if (selector === "input[data-upgrade-package]") return parsed.packages as unknown as E[];
        return [];
      },
    };
    let resolved: string | null = null;
    let onResolve: (v: string) => void = () => {};
    const donePromise = new Promise<string>((r) => { onResolve = r; });
    const shell = {
      query: (sel: string) => (sel === "[data-upgrade-wizard]" ? root : null),
      queryAll: () => [],
      resolveWith: (val: string) => {
        resolved = val;
        onResolve(val);
      },
      cancel: () => {
        if (opts.busy()) return;
        resolved = opts.cancelValue;
        onResolve(opts.cancelValue);
      },
      isBlocked: () => Boolean(opts.busy()),
      focus: () => {},
    };
    opts.wire(shell);
    await drive({
      html: () => root.innerHTML,
      plan: () => parsed.elements.get("[data-upgrade-plan]")?.innerHTML ?? "",
      installEnabled: () => parsed.elements.get('[data-modal="upgrade-install"]')?.disabled === false,
      click: (sel: string) => parsed.elements.get(sel)?.click(),
      clickCancel: () => parsed.cancels[0]?.click(),
      changeCheckbox: (sel: string, checked: boolean) => {
        const el = parsed.elements.get(sel);
        if (!el) throw new Error(`Missing checkbox ${sel}`);
        el.change(checked);
      },
    });
    return resolved ?? donePromise;
  });
};

describe("OS 9.3 Beta 1 Upgrade Wizard & Library UI", () => {
  beforeEach(() => {
    invokeMock.mockReset();
    invokeMock.mockImplementation(async (cmd: string) =>
      cmd === "get_writable_volumes" || cmd === "guest_tools_status" ? null : [],
    );
    emitMock.mockClear();
    askConfirmMock.mockReset();
    askConfirmMock.mockResolvedValue(true);
    openModalMock.mockReset();
    showToastMock.mockClear();

    store.isSettingsWindow = false;
    store.isAssistantWindow = false;
    store.isInspectorWindow = false;
    store.currentView = "library";
    store.vms = [makeMac()];
    store.selectedVmId = "mac-922";
    store.runningVmIds = new Set();
    store.sleepingVmIds.clear();
    store.snapshotsByVm.clear();
    store.snapshotsLoadedForVm.clear();
    store.vmMediaHealth.clear();
    store.vmMediaHealthInFlight.clear();
    store.writableVolumesByVm.clear();
    store.guestToolsStatusByVm.clear();
    store.sdl3WritableVolumesPending.clear();
    store.sdl3GuestToolsStatusPending.clear();
    store.sdl3WindowTitleByVm.clear();
    store.sdl3LastChromeJsonByVm.clear();
    store.consoleFrontAppByVm.clear();
    store.mcpControlByVm.clear();
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    clearUpgradeDiscStatusCache();
    store.hooks.render = vi.fn();
    store.hooks.loadVms = vi.fn(async () => store.vms);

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
          dataset: {},
          set textContent(value: string) { text = value; html = ""; },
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
    clearUpgradeDiscStatusCache();
    store.runningVmIds.clear();
    store.writableVolumesByVm.clear();
    store.guestToolsStatusByVm.clear();
    store.sdl3WritableVolumesPending.clear();
    store.sdl3GuestToolsStatusPending.clear();
    store.sdl3WindowTitleByVm.clear();
    store.sdl3LastChromeJsonByVm.clear();
    store.consoleFrontAppByVm.clear();
    store.mcpControlByVm.clear();
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    vi.unstubAllGlobals();
  });

  it("ignores non-status mock responses cleanly without poisoning cache", async () => {
    expect(isValidUpgradeDiscStatus([])).toBe(false);
    expect(isValidUpgradeDiscStatus(null)).toBe(false);
    expect(isValidUpgradeDiscStatus({})).toBe(false);

    invokeMock.mockResolvedValueOnce([]);
    const res = await refreshUpgradeDiscStatus("mac-922", true);
    expect(res).toBeNull();
    expect(store.upgradeDiscStatusByVm.has("mac-922")).toBe(false);
    expect(store.hooks.render).not.toHaveBeenCalled();

    const valid = makeStatus();
    invokeMock.mockResolvedValueOnce(valid);
    const loaded = await refreshUpgradeDiscStatus("mac-922", true);
    expect(loaded).toEqual(valid);
    expect(store.upgradeDiscStatusByVm.get("mac-922")).toEqual(valid);
    expect(store.hooks.render).toHaveBeenCalledTimes(1);
  });

  it("renders OS 9.3 Beta 1 badge alongside Spare badge in Library rows and detail pane", () => {
    const spareUpgraded = makeMac({ id: "mac-spare-93", name: "Test Spare", disposable: true });
    store.vms = [spareUpgraded];
    store.selectedVmId = spareUpgraded.id;
    store.upgradeDiscStatusByVm.set(
      spareUpgraded.id,
      makeStatus({
        currentOsVersion: "9.3 Beta 1",
        alreadyUpgraded: true,
        eligible: false,
        guestToolsStagedOnNextBoot: true,
        packages: makeStatus().packages.map((p) => ({
          ...p,
          installed: true,
          installedVersion: p.version,
        })),
      }),
    );

    const rowHtml = renderVmRow(spareUpgraded);
    expect(rowHtml).toContain("vm-row__badge--os93");
    expect(rowHtml).toContain("OS 9.3 Beta 1");
    expect(rowHtml).toContain("Spare");

    const detailHtml = renderDetailPane();
    expect(detailHtml).toContain("data-os93-upgraded-notice");
    expect(detailHtml).toContain("data-guest-tools-staged-note");
    expect(detailHtml).toContain('data-action="remove-upgrade-package"');
    expect(detailHtml).toContain('data-package-id="org.sheepstation.sheepbatchimage"');
    expect(detailHtml).toContain("restore a disk backup made before the upgrade");
    expect(detailHtml).not.toContain('data-action="install-os93-upgrade"');
  });

  it("offers Install OS 9.3 Beta 1 Upgrade button in detail pane when eligible", () => {
    store.upgradeDiscStatusByVm.set("mac-922", makeStatus());
    const detailHtml = renderDetailPane();
    expect(detailHtml).toContain("data-os93-setup");
    expect(detailHtml.match(/data-action="begin-os93-setup"/g)).toHaveLength(1);
    expect(detailHtml).toContain("Choose CD & Set Up");
  });

  it("offers the next release on a Mac that is already upgraded, and names the real versions", () => {
    store.upgradeDiscStatusByVm.set("mac-922", makeStatus({
      currentOsVersion: "9.3 Beta 1",
      targetOsVersion: "9.4",
      alreadyUpgraded: true,
      eligible: true,
    }));
    expect(renderVmRow(makeMac())).toContain(">OS 9.3 Beta 1</span>");
    const detail = renderDetailPane();
    expect(detail).toContain("SheepStation OS 9.3 Beta 1 is installed on this Mac.");
    expect(detail).not.toContain("data-os93-setup");

    store.runningVmIds = new Set(["mac-922"]);
    const running = renderDetailPane();
    expect(running).not.toContain("data-os93-running-upgrade-hint");
    expect(running).not.toContain("OS 9.4 Upgrade Ready");

    const status = store.upgradeDiscStatusByVm.get("mac-922")!;
    for (const step of ["welcome", "readme", "select", "progress", "done"] as const) {
      const html = renderUpgradeWizardStep({
        vm: makeMac(),
        status: { ...status, packages: [], readMeText: null },
        step,
        selectedPackageIds: new Set(),
        stageGuestTools: false,
        installError: null,
        installResult: null,
      });
      expect(html.replaceAll("9.3 Beta 1", "")).not.toContain("9.3");
      if (step !== "select") expect(html).toContain("OS 9.4");
    }
  });

  it("keeps installed apps selected, and says which version is there", () => {
    const [os, app] = makeStatus().packages;
    const optional = { ...app, defaultSelected: false, version: "1.1.0" };
    const select = (pkg: typeof app) => {
      const status = makeStatus({ alreadyUpgraded: true, packages: [os, pkg] });
      const selected = defaultSelectedPackageIds(status);
      return { selected, html: renderUpgradeWizardStep({
        vm: makeMac(), status, step: "select", selectedPackageIds: new Set(selected),
        stageGuestTools: false, installError: null, installResult: null,
      }) };
    };
    expect(select(optional).selected).toEqual([os.packageId]);
    const older = select({ ...optional, installed: true, installedVersion: "1.0.0" });
    expect(older.selected).toEqual([os.packageId, app.packageId]);
    expect(older.html).toContain("v1.1.0 (v1.0.0 is installed)");
    const same = select({ ...optional, installed: true, installedVersion: "1.1.0" });
    expect(same.html).toContain("v1.1.0 (already installed)");
  });

  it("says so when it cannot tell which version is on the disk", () => {
    store.upgradeDiscStatusByVm.set("mac-922", makeStatus({
      currentOsVersion: "unknown",
      eligible: false,
      ineligibleReason: "SheepStation could not read this Mac's disk <reason>.",
      packages: [],
    }));
    expect(renderVmRow(makeMac())).not.toContain("vm-row__badge--os93");
    const detail = renderDetailPane();
    expect(detail).toContain("data-os-version-unknown");
    expect(detail).toContain("disk &lt;reason&gt;.");
    expect(detail).not.toContain('data-action="install-os93-upgrade"');
  });

  it("renders all 5 wizard steps with default selections (OS 9.3 Core + SheepBatchImage checked, Guest Tools unchecked)", () => {
    const status = makeStatus();
    const defaults = defaultSelectedPackageIds(status);
    expect(defaults).toEqual(["org.sheepstation.os", "org.sheepstation.sheepbatchimage"]);

    const groups = upgradeWizardPackageGroups(status.packages);
    expect(groups.osCore?.packageId).toBe("org.sheepstation.os");
    expect(groups.nativeRustApps).toHaveLength(1);
    expect(groups.classicSheepApps).toHaveLength(0);

    const vm = makeMac();
    const selectedSet = new Set(defaults);

    const welcomeHtml = renderUpgradeWizardStep({
      vm,
      status,
      step: "welcome",
      selectedPackageIds: selectedSet,
      stageGuestTools: false,
      installError: null,
      installResult: null,
    });
    expect(welcomeHtml).toContain('data-upgrade-step="welcome"');
    expect(welcomeHtml).toContain("Release-pinned SHA-256 verification");
    expect(welcomeHtml).toContain('data-modal="upgrade-next"');
    expect(welcomeHtml).not.toContain("data-action=");

    const readmeHtml = renderUpgradeWizardStep({
      vm,
      status,
      step: "readme",
      selectedPackageIds: selectedSet,
      stageGuestTools: false,
      installError: null,
      installResult: null,
    });
    expect(readmeHtml).toContain('data-upgrade-step="readme"');
    expect(readmeHtml).toContain("Preserves all user files");
    expect(readmeHtml).toContain('tabindex="0"');

    const selectHtml = renderUpgradeWizardStep({
      vm,
      status,
      step: "select",
      selectedPackageIds: selectedSet,
      stageGuestTools: false,
      installError: null,
      installResult: null,
    });
    expect(selectHtml).toContain('data-upgrade-step="select"');
    expect(selectHtml).toContain('role="group"');
    expect(selectHtml).toMatch(/data-upgrade-package="org\.sheepstation\.os"[^>]*checked[^>]*disabled/);
    expect(selectHtml).toMatch(/data-upgrade-package="org\.sheepstation\.sheepbatchimage"[^>]*checked/);
    expect(selectHtml).not.toContain("Classic Sheep Apps");
    expect(selectHtml).toContain("Stage Guest Tools 16 Disc on Next Boot");
    expect(selectHtml).not.toMatch(/id="upgrade-stage-guest-tools"[^>]*checked/);
    expect(selectHtml).toContain(
      "Hosted OpenGL Preview, SheepStation Agent, MCP automation, Hybrid, and WebView remain off by default.",
    );

    const selectUnavailableToolsHtml = renderUpgradeWizardStep({
      vm,
      status: makeStatus({ guestToolsAvailable: false }),
      step: "select",
      selectedPackageIds: selectedSet,
      stageGuestTools: false,
      installError: null,
      installResult: null,
    });
    expect(selectUnavailableToolsHtml).toMatch(/id="upgrade-stage-guest-tools"[^>]*disabled/);

    // Classic Sheep Apps appear dynamically only when catalog entries exist.
    const withClassic = makeStatus({
      packages: [
        ...status.packages,
        {
          packageId: "org.sheepstation.classicdemo",
          title: "Classic Demo",
          description: "Optional classic utility.",
          category: "classic_sheep_app",
          version: "1.0.0",
          kind: "app",
          defaultSelected: false,
          installed: false,
          installedVersion: null,
        },
      ],
    });
    const selectWithClassicHtml = renderUpgradeWizardStep({
      vm,
      status: withClassic,
      step: "select",
      selectedPackageIds: new Set(defaultSelectedPackageIds(withClassic)),
      stageGuestTools: false,
      installError: null,
      installResult: null,
    });
    expect(selectWithClassicHtml).toContain("Classic Sheep Apps");
    expect(selectWithClassicHtml).toContain("Classic Demo");
  });

  it("walks 5-step modal transitions, runs install_bundled_os93_upgrade, and handles errors", async () => {
    const vm = makeMac();
    const status = makeStatus();

    // 1. Happy path: welcome -> readme -> select (toggle guest tools) -> install -> done -> start
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "install_bundled_os93_upgrade") {
        expect(store.storageBusy).not.toBeNull();
        return {
          vmId: "mac-922",
          newOsVersion: "9.3 Beta 1",
          installedPackages: ["org.sheepstation.os", "org.sheepstation.sheepbatchimage"],
          notes: ["“StartupScreen” in “System Folder” stays as it is <because>."],
          startupPictureInstalled: false,
          catalogSha256: "a".repeat(64),
          guestToolsStaged: true,
        };
      }
      if (cmd === "get_upgrade_disc_status") {
        return makeStatus({ currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true, eligible: false, guestToolsStagedOnNextBoot: true });
      }
      return [];
    });

    mountWizard(async (dom) => {
      expect(dom.html()).toContain('data-upgrade-step="welcome"');
      dom.click('[data-modal="upgrade-next"]');
      expect(dom.html()).toContain('data-upgrade-step="readme"');
      dom.click('[data-modal="upgrade-next"]');
      expect(dom.html()).toContain('data-upgrade-step="select"');
      dom.changeCheckbox("#upgrade-stage-guest-tools", true);
      await vi.waitFor(() => expect(dom.installEnabled()).toBe(true));
      dom.click('[data-modal="upgrade-install"]');
      await vi.waitFor(() => {
        expect(dom.html()).toContain('data-upgrade-step="done"');
      });
      expect(store.storageBusy).toBeNull();
      expect(dom.html()).toContain("OS 9.3 Core");
      expect(dom.html()).toContain("SheepBatchImage (Native Rust)");
      expect(dom.html()).toContain("Guest Tools 16");
      expect(dom.html()).toContain("“StartupScreen” in “System Folder” stays as it is &lt;because&gt;.");
      dom.click('[data-modal="upgrade-start"]');
    });

    const outcome = await showUpgradeWizardModal(vm, status);
    expect(outcome).toBe("start");
    expect(invokeMock).toHaveBeenCalledWith("install_bundled_os93_upgrade", {
      id: "mac-922",
      selectedPackageIds: ["org.sheepstation.os", "org.sheepstation.sheepbatchimage"],
      stageGuestTools: true,
    });
    expect(emitMock).toHaveBeenCalledWith("vm-updated", { id: "mac-922" });

    // 2. Failure path: displays .modal-panel__error, clears storageBusy, allows Back -> Cancel
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "install_bundled_os93_upgrade") throw new Error("Disk busy during upgrade");
      return [];
    });
    mountWizard(async (dom) => {
      dom.click('[data-modal="upgrade-next"]');
      dom.click('[data-modal="upgrade-next"]');
      await vi.waitFor(() => expect(dom.installEnabled()).toBe(true));
      dom.click('[data-modal="upgrade-install"]');
      await vi.waitFor(() => {
        expect(dom.html()).toContain("modal-panel__error");
      });
      expect(dom.html()).toContain("Disk busy during upgrade");
      expect(dom.html()).toContain("the installation may still complete");
      expect(store.storageBusy).toBeNull();
      dom.click('[data-modal="upgrade-back"]');
      expect(dom.html()).toContain('data-upgrade-step="select"');
      dom.clickCancel();
    });

    const failOutcome = await showUpgradeWizardModal(vm, status);
    expect(failOutcome).toBe("cancelled");
  });

  it("shows what stays as it is before Install, and again when the selection changes", async () => {
    const both = ["org.sheepstation.os", "org.sheepstation.sheepbatchimage"];
    const answers: Array<(notes: string[] | Error) => void> = [];
    invokeMock.mockImplementation((cmd: string) =>
      cmd === "preview_bundled_os93_upgrade"
        ? new Promise((resolve, reject) => {
          answers.push((result) => (result instanceof Error ? reject(result) : resolve(result)));
        })
        : Promise.resolve([]));
    const asked = () =>
      invokeMock.mock.calls
        .filter(([cmd]) => cmd === "preview_bundled_os93_upgrade")
        .map(([, args]) => (args as { selectedPackageIds: string[] }).selectedPackageIds);
    const batch = "#upgrade-pkg-org-sheepstation-sheepbatchimage";

    mountWizard(async (dom) => {
      dom.click('[data-modal="upgrade-next"]');
      expect(asked()).toEqual([]);
      dom.click('[data-modal="upgrade-next"]');
      expect(dom.plan()).toContain("Checking the disk of My Power Mac");
      expect(dom.installEnabled()).toBe(false);
      dom.click('[data-modal="upgrade-install"]');
      expect(dom.html()).toContain('data-upgrade-step="select"');

      // A change during a check waits for it, and the outdated answer is never shown.
      dom.changeCheckbox(batch, false);
      dom.changeCheckbox(batch, true);
      dom.changeCheckbox(batch, false);
      expect(asked()).toEqual([both]);
      answers[0](["Outdated."]);
      await vi.waitFor(() => expect(answers).toHaveLength(2));
      expect(dom.plan()).toContain("Checking");
      expect(asked()).toEqual([both, both.slice(0, 1)]);
      answers[1](["“StartupScreen” in “System Folder” stays as it is <because>."]);
      await vi.waitFor(() => expect(dom.installEnabled()).toBe(true));
      expect(dom.plan()).not.toContain("Outdated.");
      expect(dom.plan()).toContain("“StartupScreen” in “System Folder” stays as it is &lt;because&gt;.");
      expect(dom.plan()).toContain("installs only once");
      expect(dom.plan()).toContain("Put a missing folder back.");
      expect(dom.plan()).not.toContain("—");

      // A refusal says why and keeps Install off.
      dom.changeCheckbox(batch, true);
      expect(dom.installEnabled()).toBe(false);
      await vi.waitFor(() => expect(answers).toHaveLength(3));
      answers[2](new Error("It needs <Paint> 2.0.0 or later."));
      await vi.waitFor(() => expect(dom.plan()).toContain('role="alert"'));
      expect(dom.plan()).toContain("It needs &lt;Paint&gt; 2.0.0 or later.");
      expect(dom.installEnabled()).toBe(false);

      // Back and Continue checks again.
      dom.click('[data-modal="upgrade-back"]');
      dom.click('[data-modal="upgrade-next"]');
      await vi.waitFor(() => expect(answers).toHaveLength(4));
      answers[3]([]);
      await vi.waitFor(() => expect(dom.installEnabled()).toBe(true));
      expect(dom.plan()).toContain("Everything you select can be installed.");
      dom.clickCancel();
    });
    expect(await showUpgradeWizardModal(makeMac(), makeStatus())).toBe("cancelled");
    expect(invokeMock).not.toHaveBeenCalledWith("install_bundled_os93_upgrade", expect.anything());
  });

  it("promises the new startup picture only when it was installed", () => {
    const done = (startupPictureInstalled: boolean) =>
      renderUpgradeWizardStep({
        vm: makeMac(),
        status: makeStatus(),
        step: "done",
        selectedPackageIds: new Set(["org.sheepstation.os"]),
        stageGuestTools: false,
        installError: null,
        installResult: {
          vmId: "mac-922",
          newOsVersion: "9.3 Beta 1",
          installedPackages: ["org.sheepstation.os"],
          notes: [],
          startupPictureInstalled,
          catalogSha256: "a".repeat(64),
          guestToolsStaged: false,
        },
      });
    expect(done(true)).toContain("to see the SheepStation OS 9.3 Beta 1 boot splash screen");
    expect(done(false)).not.toContain("boot splash screen");
    expect(done(false)).toContain("It keeps the startup picture it had.");
  });

  it("handles remove-upgrade-package action with forward-only confirmation", async () => {
    const statusAfterRemove = makeStatus({
      currentOsVersion: "9.3 Beta 1",
      alreadyUpgraded: true,
      eligible: false,
      packages: [
        {
          ...makeStatus().packages[0],
          installed: true,
          installedVersion: "9.3.0-beta.1",
        },
        {
          ...makeStatus().packages[1],
          installed: false,
          installedVersion: null,
        },
      ],
    });
    store.upgradeDiscStatusByVm.set("mac-922", makeStatus({
      currentOsVersion: "9.3 Beta 1",
      alreadyUpgraded: true,
      eligible: false,
      packages: makeStatus().packages.map((p) => ({ ...p, installed: true, installedVersion: p.version })),
    }));
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "remove_upgrade_package") return statusAfterRemove;
      if (cmd === "list_vms") return store.vms;
      if (cmd === "library_load_error") return null;
      return [];
    });

    const target = {
      dataset: { packageId: "org.sheepstation.sheepbatchimage" },
    } as unknown as HTMLElement;
    await handleLibraryAction("remove-upgrade-package", target, "mac-922", vi.fn());

    expect(askConfirmMock).toHaveBeenCalledWith(
      expect.objectContaining({
        id: "remove-upgrade-package-confirm",
        destructive: true,
        body: expect.stringContaining("forward-only"),
      }),
    );
    expect(invokeMock).toHaveBeenCalledWith("remove_upgrade_package", {
      id: "mac-922",
      packageId: "org.sheepstation.sheepbatchimage",
    });
    expect(store.upgradeDiscStatusByVm.get("mac-922")).toEqual(statusAfterRemove);
  });

  it("uses release-pinned wording (no stale 'signed' Upgrade Disc phrasing, zero em dashes)", () => {
    const capHtml = renderMachineCapabilityControl(makeMac(), false);
    expect(capHtml).toContain("universal Mac OS 9.2.2 CD");
    expect(capHtml).not.toContain("signed SheepStation Upgrade Disc");
    expect(capHtml).not.toContain("—");

    store.wizardStep = 6;
    store.wizardState.machineTarget = "newworld";
    store.wizardState.machineCapability = "enhanced";
    store.wizardState.targetReady = true;
    const wizHtml = renderWizardStep();
    expect(wizHtml).toContain("SheepStation 9.3 companion");
    expect(wizHtml).not.toContain("signed Upgrade Disc");
    expect(wizHtml).not.toContain("—");

    const wizardStepHtml = renderUpgradeWizardStep({
      vm: makeMac(),
      status: makeStatus(),
      step: "welcome",
      selectedPackageIds: new Set(["org.sheepstation.os"]),
      stageGuestTools: false,
      installError: null,
      installResult: null,
    });
    expect(wizardStepHtml).not.toContain("—");
  });

  it("does not trigger render in Inspector window when refreshUpgradeDiscStatus resolves", async () => {
    store.isInspectorWindow = true;
    store.currentView = "inspector";
    invokeMock.mockResolvedValueOnce(makeStatus());
    const res = await refreshUpgradeDiscStatus("mac-922", true);
    expect(res).not.toBeNull();
    expect(store.hooks.render).not.toHaveBeenCalled();

    store.isInspectorWindow = false;
    store.currentView = "library";
  });

  it("does not offer setup from a stale eligible status while running", () => {
    store.runningVmIds = new Set(["mac-922"]);
    store.upgradeDiscStatusByVm.set("mac-922", makeStatus({ eligible: true }));
    expect(renderDetailPane()).not.toContain("data-os93-running-upgrade-hint");
    expect(renderDetailPane()).not.toContain('data-action="begin-os93-setup"');
  });

  it("hides OS 9.3 running upgrade hint for ineligible Macs and other blockers", () => {
    store.runningVmIds = new Set(["mac-922"]);
    const runningStatus = makeStatus({
      eligible: false,
      ineligibleReason: "Shut down this Mac before installing the OS upgrade.",
    });

    // Already upgraded
    store.upgradeDiscStatusByVm.set(
      "mac-922",
      makeStatus({
        alreadyUpgraded: true,
        eligible: false,
        ineligibleReason: "This Mac already has SheepStation OS 9.3 Beta 1, the version on this app's Upgrade Disc.",
      }),
    );
    expect(renderDetailPane()).not.toContain("data-os93-running-upgrade-hint");

    // Faithful capability
    store.vms = [makeMac({ machine_capability: null })];
    store.upgradeDiscStatusByVm.set("mac-922", runningStatus);
    expect(renderDetailPane()).not.toContain("data-os93-running-upgrade-hint");

    // Disposable Spare Mac
    store.vms = [makeMac({ disposable: true })];
    store.upgradeDiscStatusByVm.set("mac-922", runningStatus);
    expect(renderDetailPane()).not.toContain("data-os93-running-upgrade-hint");

    // Still installing
    store.vms = [makeMac({ newworld_boot_role: "installer" })];
    store.upgradeDiscStatusByVm.set("mac-922", runningStatus);
    expect(renderDetailPane()).not.toContain("data-os93-running-upgrade-hint");

    // Unrelated blocker (e.g., policy marker / unsettled NVRAM)
    store.vms = [makeMac()];
    store.upgradeDiscStatusByVm.set(
      "mac-922",
      makeStatus({
        eligible: false,
        ineligibleReason: "NVRAM changes are pending from the last run.",
      }),
    );
    expect(renderDetailPane()).not.toContain("data-os93-running-upgrade-hint");
  });

  it("refreshes upgrade disc status when runningPoller sees start and stop transitions", async () => {
    const runningStatus = makeStatus({
      eligible: false,
      ineligibleReason: "Shut down this Mac before installing the OS upgrade.",
    });
    const stoppedStatus = makeStatus({ eligible: true, ineligibleReason: null });
    let backendRunning: string[] = ["mac-922", "mac-other"];
    let nextStatus = runningStatus;
    let nextProfile = makeMac({ os93_setup: "checking" });

    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "get_running_vms") return backendRunning;
      if (cmd === "get_vm_launch_times") return {};
      if (cmd === "get_upgrade_disc_status") return nextStatus;
      if (cmd === "list_vms") return [nextProfile];
      if (cmd === "library_load_error") return null;
      if (cmd === "get_writable_volumes" || cmd === "guest_tools_status") return null;
      return [];
    });

    // Stopped -> running transition
    await runningPoller.poll();
    await vi.waitFor(() => {
      expect(store.upgradeDiscStatusByVm.get("mac-922")).toEqual(runningStatus);
    });
    const callsForMacAfterStart = invokeMock.mock.calls.filter(
      ([c, args]) => c === "get_upgrade_disc_status" && (args as { id?: string })?.id === "mac-922",
    ).length;
    expect(callsForMacAfterStart).toBe(1);

    // A normal stop must reload the verified profile even while another Mac stays running.
    backendRunning = ["mac-other"];
    nextStatus = stoppedStatus;
    nextProfile = makeMac({ os93_setup: null });
    await runningPoller.poll();
    await vi.waitFor(() => {
      expect(store.upgradeDiscStatusByVm.get("mac-922")).toEqual(stoppedStatus);
    });
    const callsForMacAfterStop = invokeMock.mock.calls.filter(
      ([c, args]) => c === "get_upgrade_disc_status" && (args as { id?: string })?.id === "mac-922",
    ).length;
    expect(callsForMacAfterStop).toBeGreaterThanOrEqual(2);
    expect(store.vms.find((vm) => vm.id === "mac-922")?.os93_setup).toBeNull();
  });

  it("explains on the media page that OS 9.3 starts from a 9.2.2 installer or system disk", () => {
    store.wizardStep = 2;
    store.wizardState.machineTarget = "newworld";
    store.wizardState.machineCapability = "enhanced";
    store.wizardState.osTarget = "macos922";
    store.wizardState.targetDiskMode = "create";
    const createHtml = renderWizardStep();
    expect(createHtml).toContain("data-os93-installer-note");
    expect(createHtml).toContain("universal Mac OS 9.2.2 CD");
    expect(createHtml).toContain("Install SheepStation OS 9.3");
    expect(createHtml).not.toContain("—");

    store.wizardState.targetDiskMode = "existing";
    const existingHtml = renderWizardStep();
    expect(existingHtml).toContain("data-os93-installer-note");
    expect(existingHtml).toContain("universal Mac OS 9.2.2 CD");
    expect(existingHtml).toContain("skip Apple's installer");
    expect(existingHtml).not.toContain("—");

    store.wizardState.machineCapability = "faithful";
    store.wizardState.targetDiskMode = "create";
    const faithfulHtml = renderWizardStep();
    expect(faithfulHtml).not.toContain("data-os93-installer-note");
  });
  it("keeps new-disk and imported-disk advice separate while the format check settles", () => {
    store.wizardStep = 2;
    Object.assign(store.wizardState, {
      machineTarget: "newworld", machineCapability: "enhanced", osTarget: "macos922",
      targetDiskMode: "create", mediaReady: true, preformatReady: null, diskPath: "/media/Apple.iso",
    });
    const media = renderWizardStep();
    expect(media).toContain("Checking disk format");
    expect(media).not.toContain("initialize it with Drive Setup");
    store.wizardState.preformatReady = false;
    expect(renderWizardStep()).toContain("initialize it with Drive Setup");
    store.wizardState.preformatReady = null;
    store.wizardStep = 3;
    const waiting = renderWizardStep();
    expect(waiting).toContain("checking disk format");
    expect(waiting).not.toContain("Initialize this new disk");
    expect(waiting).toContain("Quit");
    expect(waiting).not.toContain("skip Apple's installer");
    store.wizardState.preformatReady = false;
    expect(renderWizardStep()).toContain("Initialize this new disk");
    store.wizardState.preformatReady = true;
    expect(renderWizardStep()).toContain("ready to install");
    Object.assign(store.wizardState, { targetDiskMode: "existing", targetDiskPath: "/a.dsk", cdPath: "/media/Apple.iso" });
    const copied = renderWizardStep();
    expect(copied).toContain("skip Apple's installer");
    expect(copied).not.toContain("choose <strong>Quit");
    expect(copied).toContain("Installer CD: Apple.iso");
  });

  it("blocks saving and suspending active or deferred setup without blocking ordinary Macs", () => {
    const vm = store.vms[0];
    store.upgradeDiscStatusByVm.set(vm.id, makeStatus());
    store.snapshotsLoadedForVm.add(vm.id);
    store.runningVmIds.add(vm.id);
    const check = (blocked: boolean) => {
      const html = renderDetailPane();
      for (const action of ["save-snapshot", "suspend-to-disk"]) {
        const button = html.match(new RegExp(`<button [^>]*data-action="${action}"[^>]*>`))?.[0];
        expect(button).toBeDefined();
        expect(button?.includes(" disabled")).toBe(blocked);
      }
      return html;
    };
    check(false);
    vm.os93_setup = "incomplete";
    expect(check(true)).toContain("Retry with CD");
    vm.os93_setup = "checking";
    expect(check(true)).not.toContain("Save a snapshot or suspend");
    vm.os93_setup = null;
    vm.os93_setup_deferred = true;
    expect(check(true)).toContain("disk backup from before setup");
    vm.disposable = true;
    expect(check(true)).toContain("original Mac and create a new Spare Mac");
    vm.disposable = false;
    vm.machine_capability = null;
    check(true);
    vm.os93_setup_deferred = false;
    check(false);
  });

  it("resumes installer setup with normal launch and retries incomplete installed disks with a CD", () => {
    store.upgradeDiscStatusByVm.set("mac-922", makeStatus({ eligible: false }));
    const vm = store.vms.find((vm) => vm.id === "mac-922")!;
    vm.os93_setup = "pending";
    vm.newworld_boot_role = "installer";
    const pending = renderDetailPane();
    expect(pending.match(/data-action="launch"/g)).toHaveLength(1);
    expect(pending).toContain("Continue Setup");
    expect(pending).not.toContain(">Start Up</button>");
    expect(renderDetailPane()).toContain("both discs are reattached");
    vm.os93_setup = "checking";
    expect(renderDetailPane()).toContain("Shut down normally to verify");
    vm.os93_setup = "incomplete";
    vm.newworld_boot_role = "installed";
    expect(renderDetailPane()).toContain("Retry with CD");
    expect(renderDetailPane().match(/data-action="begin-os93-setup"/g)).toHaveLength(1);
    expect(renderDetailPane()).toContain("installation is incomplete");
    store.runningVmIds = new Set([vm.id]);
    const running = renderDetailPane();
    expect(running).toContain("shut down this Mac and choose Retry with CD");
    expect(running).not.toContain("Change CD");
    expect(running).not.toContain("Install SheepStation OS 9.3");
    vm.newworld_boot_role = "installer";
    expect(renderDetailPane()).toContain("Install SheepStation OS 9.3");
    expect(renderDetailPane()).toContain("Change CD");
    store.runningVmIds.clear();
    store.upgradeDiscStatusByVm.set("mac-922", makeStatus({ alreadyUpgraded: true }));
    expect(renderDetailPane()).not.toContain("data-os93-setup");
  });

  it("requires a separate CD for Enhanced imports and omits that choice for Faithful", () => {
    store.wizardStep = 2;
    Object.assign(store.wizardState, { machineTarget: "newworld", machineCapability: "enhanced", osTarget: "macos922", targetDiskMode: "existing", mediaReady: true, cdPath: "" });
    expect(renderWizardStep()).toContain("No CD selected");
    expect(renderWizardStep()).toMatch(/data-action="wizard-next" disabled/);
    store.wizardState.cdPath = "/universal.iso";
    expect(renderWizardStep()).not.toMatch(/data-action="wizard-next" disabled/);
    store.wizardState.machineCapability = "faithful";
    expect(renderWizardStep()).not.toContain("Also required");
  });

  it("puts Change CD first and uses recorded versions after verification or rollback", () => {
    const vm = store.vms.find((vm) => vm.id === "mac-922")!;
    vm.os93_setup = "pending";
    vm.newworld_boot_role = "target-failed";
    store.upgradeDiscStatusByVm.set(vm.id, makeStatus({ eligible: false }));
    const detail = renderDetailPane();
    expect(detail.indexOf('data-action="begin-os93-setup"')).toBeLessThan(detail.indexOf("<strong>Set up OS 9.3"));
    expect(detail).toContain("Change CD…");
    store.upgradeDiscStatusByVm.set(vm.id, makeStatus({ currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true }));
    const upgradedRow = renderVmRow(vm);
    expect(upgradedRow).toContain(">OS 9.3 Beta 1</span>");
    expect(upgradedRow).toContain("SheepStation OS (9.2.2 base)");
    expect(upgradedRow).not.toContain("Mac OS 9.2.2");
    vm.os_version = "SheepStation OS 9.3 Beta 1";
    store.upgradeDiscStatusByVm.set(vm.id, makeStatus({ currentOsVersion: "9.2.2" }));
    expect(renderVmRow(vm)).not.toContain("SheepStation OS 9.3 Beta 1");
    expect(renderVmRow(vm)).toContain("Mac OS 9.2.2");
  });

  it("renders Library row subtitles cleanly across all 7 OS and upgrade states", () => {
    // 1. Upgraded OS 9.3 Mac after upgradeDiscStatusByVm loads
    const upgraded = makeMac({ id: "mac-93", name: "Studio 9.3" });
    store.upgradeDiscStatusByVm.set(upgraded.id, makeStatus({ currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true }));
    const row1 = renderVmRow(upgraded);
    expect(row1).toContain(">OS 9.3 Beta 1</span>");
    expect(row1).toContain('data-os-icon="os93"');
    expect(row1).toContain('<span class="vm-row__meta">SheepStation OS (9.2.2 base)</span>');
    expect(row1).not.toContain("Mac OS 9.2.2");
    expect(row1).not.toContain("SheepStation OS 9.3 Beta 1");

    // 2. Upgraded Spare Mac
    const spare = makeMac({ id: "spare-93", name: "Studio 9.3 (Spare)", disposable: true });
    store.upgradeDiscStatusByVm.set(spare.id, makeStatus({ currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true }));
    const row2 = renderVmRow(spare);
    expect(row2).toContain(">OS 9.3 Beta 1</span>");
    expect(row2).toContain(">Spare</span>");
    expect(row2).toContain('<span class="vm-row__meta">SheepStation OS (9.2.2 base) · Disposable copy</span>');
    expect(row2).not.toContain("Mac OS 9.2.2");

    // 3. Upgraded OS 9.3 Mac before upgradeDiscStatusByVm loads
    const pendingStatus = makeMac({ id: "mac-pending", name: "Pending Status" });
    const row3 = renderVmRow(pendingStatus);
    expect(row3).not.toContain("vm-row__badge--os93");
    expect(row3).toContain('<span class="vm-row__meta">Mac OS 9.2.2</span>');

    // 4. After rename (profile reloaded while upgradeDiscStatusByVm remains populated)
    const renamed = { ...upgraded, name: "Renamed Studio" };
    const row4 = renderVmRow(renamed);
    expect(row4).toContain("Renamed Studio");
    expect(row4).toContain(">OS 9.3 Beta 1</span>");
    expect(row4).toContain('<span class="vm-row__meta">SheepStation OS (9.2.2 base)</span>');

    // 5. After restoring a 9.2.2 backup (even with stale vm.os_version)
    const restored = makeMac({ id: "mac-restored", os_version: "SheepStation OS 9.3 Beta 1" });
    store.upgradeDiscStatusByVm.set(restored.id, makeStatus({ currentOsVersion: "9.2.2", alreadyUpgraded: false }));
    const row5 = renderVmRow(restored);
    expect(row5).not.toContain("vm-row__badge--os93");
    expect(row5).toContain('<span class="vm-row__meta">Mac OS 9.2.2</span>');
    expect(row5).not.toContain("9.3");

    // 6. Classic Faithful Macs (9.2.2, 9.0.4, 8.6)
    const faithful922 = makeMac({ id: "cf-922", machine_capability: null, os_version: "Mac OS 9.2.2" });
    const faithful904 = makeMac({ id: "cf-904", machine_target: "oldworld", machine_capability: null, os_version: "Mac OS 9.0.4" });
    const faithful86 = makeMac({ id: "cf-86", machine_target: "oldworld", machine_capability: null, os_version: "Mac OS 8.6" });
    for (const [candidate, expectedMeta] of [
      [faithful922, "Mac OS 9.2.2"],
      [faithful904, "Mac OS 9.0.4"],
      [faithful86, "Mac OS 8.6"],
    ] as const) {
      const html = renderVmRow(candidate);
      expect(html).not.toContain("vm-row__badge--os93");
      expect(html).toContain(`<span class="vm-row__meta">${expectedMeta}</span>`);
    }

    // 7. Unset / non-"Mac OS " os_version and unreadable disk ("unknown")
    const unsetPreboot = makeMac({ id: "new-mac", os_version: null });
    expect(renderVmRow(unsetPreboot)).toContain('<span class="vm-row__meta">Mac OS 9.2.2</span>');
    const upgradedBare = makeMac({ id: "mac-bare", os_version: "9.2.2" });
    store.upgradeDiscStatusByVm.set(upgradedBare.id, makeStatus({ currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true }));
    expect(renderVmRow(upgradedBare)).toContain('<span class="vm-row__meta">SheepStation OS</span>');
    const unknownDisk = makeMac({ id: "mac-unknown" });
    store.upgradeDiscStatusByVm.set(unknownDisk.id, makeStatus({ currentOsVersion: "unknown", alreadyUpgraded: false }));
    const unknownRow = renderVmRow(unknownDisk);
    expect(unknownRow).not.toContain("vm-row__badge--os93");
    expect(unknownRow).toContain('<span class="vm-row__meta">OS version unknown</span>');
  });

  it("resynchronizes a running title and Dock chrome when recorded status changes without a new polling loop", async () => {
    store.runningVmIds = new Set(["mac-922"]);
    store.sdl3WindowTitleByVm.clear();
    store.sdl3LastChromeJsonByVm.clear();
    invokeMock.mockImplementation(async (cmd) => cmd === "get_upgrade_disc_status"
      ? makeStatus({ currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true }) : null);
    await refreshUpgradeDiscStatus("mac-922");
    await vi.waitFor(() => {
      expect(invokeMock).toHaveBeenCalledWith(
        "set_vm_window_title",
        expect.objectContaining({ id: "mac-922", title: expect.stringContaining("SheepStation OS 9.3 Beta 1") }),
      );
      expect(invokeMock).toHaveBeenCalledWith(
        "sync_vm_sdl3_chrome",
        expect.objectContaining({
          id: "mac-922",
          stateJson: expect.stringContaining('"os_version":"SheepStation OS 9.3 Beta 1"'),
        }),
      );
    });
    const titleWrites = invokeMock.mock.calls.filter(([cmd]) => cmd === "set_vm_window_title").length;
    const chromeWrites = invokeMock.mock.calls.filter(([cmd]) => cmd === "sync_vm_sdl3_chrome").length;
    await refreshUpgradeDiscStatus("mac-922");
    expect(invokeMock.mock.calls.filter(([cmd]) => cmd === "set_vm_window_title")).toHaveLength(titleWrites);
    expect(invokeMock.mock.calls.filter(([cmd]) => cmd === "sync_vm_sdl3_chrome")).toHaveLength(chromeWrites);
  });

  it("re-syncs the SDL3 window title with frontApp and MCP tag immediately on live rename", async () => {
    const vm = store.vms.find((candidate) => candidate.id === "mac-922")!;
    store.runningVmIds = new Set([vm.id]);
    store.sdl3WindowTitleByVm.clear();
    store.sdl3LastChromeJsonByVm.clear();
    store.consoleFrontAppByVm.set(vm.id, "SimpleText");
    store.mcpControlByVm.set(vm.id, {
      vmId: vm.id,
      active: true,
      clientId: "agent-1",
      clientName: "Agent",
      pausedByUser: false,
      manuallyPaused: false,
      pausedReason: null,
    });
    store.upgradeDiscStatusByVm.set(vm.id, makeStatus({ currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true }));

    const renamedVm = { ...vm, name: "Renamed 9.3 Mac" };
    openModalMock.mockResolvedValueOnce("Renamed 9.3 Mac");
    store.hooks.loadVms = vi.fn(async () => [renamedVm]);
    invokeMock.mockImplementation(async (cmd) => {
      if (cmd === "list_vms") return [renamedVm];
      if (cmd === "library_load_error") return null;
      return null;
    });

    const target = { dataset: {} } as unknown as HTMLElement;
    await handleLibraryAction("rename", target, vm.id, vi.fn());

    await vi.waitFor(() => {
      expect(invokeMock).toHaveBeenCalledWith("update_vm_setting", {
        id: vm.id,
        key: "name",
        value: "Renamed 9.3 Mac",
      });
      expect(invokeMock).toHaveBeenCalledWith("set_vm_window_title", {
        id: vm.id,
        title: "SheepStation OS 9.3 Beta 1 — Renamed 9.3 Mac — SimpleText [Remote Control: Agent]",
      });
      expect(invokeMock).toHaveBeenCalledWith(
        "sync_vm_sdl3_chrome",
        expect.objectContaining({
          id: vm.id,
          stateJson: expect.stringContaining('"mac_name":"Renamed 9.3 Mac"'),
        }),
      );
    });
    store.consoleFrontAppByVm.delete(vm.id);
    store.mcpControlByVm.delete(vm.id);
  });

});

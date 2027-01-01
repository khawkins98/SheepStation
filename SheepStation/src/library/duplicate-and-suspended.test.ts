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

import type { SnapshotSummary, VmProfile } from "../shared/ipc-types.ts";
import { store } from "../state/app-store.ts";
import { handleLibraryAction, loadVms } from "./library-actions.ts";
import { readMissingSnapshotLists, refreshSnapshotsForVm, renderVmRow } from "./library-view.ts";
import mainTs from "../main.ts?raw";

function makeMac(overrides: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "mac-1",
    name: "My Mac",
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

function snapshot(name: string): SnapshotSummary {
  return { id: `snap-${name}`, name, createdUnixMs: 1 } as SnapshotSummary;
}

/** Answers list_vm_snapshots from a table; a missing Mac rejects, like an unreadable folder. */
function answerSnapshots(table: Record<string, SnapshotSummary[]>): void {
  invokeMock.mockImplementation(async (command: string, args?: { id?: string }) => {
    if (command !== "list_vm_snapshots") return null;
    const list = table[args?.id ?? ""];
    if (!list) throw new Error("unreadable");
    return list;
  });
}

const snapshotReads = () =>
  invokeMock.mock.calls.filter(([command]) => command === "list_vm_snapshots").map(([, args]) => args.id);

const render = vi.fn();

beforeEach(() => {
  invokeMock.mockReset();
  invokeMock.mockResolvedValue(null);
  showToastMock.mockClear();
  render.mockClear();

  store.isSettingsWindow = false;
  store.isAssistantWindow = false;
  store.currentView = "library";
  store.vms = [makeMac(), makeMac({ id: "mac-2", name: "Second Mac" })];
  store.runningVmIds = new Set();
  store.selectedVmId = "mac-1";
  store.snapshotsByVm.clear();
  store.snapshotsLoadedForVm.clear();
  store.storageBusyStack.length = 0;
  store.storageBusySuspendedCount = 0;
  store.storageBusy = null;
  store.hooks.render = render;
  store.hooks.loadVms = vi.fn(async () => store.vms);

  vi.stubGlobal("localStorage", { getItem: () => null, setItem: () => {}, removeItem: () => {} });
  vi.stubGlobal("document", {
    body: { appendChild: vi.fn() },
    getElementById: () => null,
    querySelector: () => null,
    createElement: () => {
      let text = "";
      let html = "";
      return {
        set textContent(value: string) { text = value; },
        set innerHTML(value: string) { html = value; },
        get innerHTML() { return html || text.replaceAll("&", "&amp;").replaceAll("<", "&lt;"); },
        setAttribute: () => {},
        querySelector: () => null,
        remove: () => {},
      };
    },
  });
});

afterEach(() => vi.unstubAllGlobals());

describe("Duplicate names the copy after its Mac", () => {
  const duplicate = async (dataset: Record<string, string>) => {
    invokeMock.mockImplementation(async (command: string) => {
      if (command === "duplicate_vm") return makeMac({ id: "mac-3" });
      return command === "list_vms" ? store.vms : null;
    });
    await handleLibraryAction("duplicate", { dataset } as unknown as HTMLElement, "mac-1", () => {});
    return invokeMock.mock.calls.find(([command]) => command === "duplicate_vm")?.[1];
  };

  it("uses the Mac's own name when the Machine menu sends only its id", async () => {
    expect(await duplicate({})).toEqual({ id: "mac-1", newName: "My Mac (Copy)" });
  });

  it("names the same copy from the Actions menu, which sends the name", async () => {
    expect(await duplicate({ name: "My Mac" })).toEqual({ id: "mac-1", newName: "My Mac (Copy)" });
  });

  it("names the running Mac when it asks for it to be shut down first", async () => {
    store.runningVmIds = new Set(["mac-1"]);
    expect(await duplicate({})).toBeUndefined();
    expect(showToastMock.mock.calls[0][0]).toContain("“My Mac”");
  });
});

describe("the Mac list says Suspended without the Mac being selected", () => {
  it("reads the list of every Mac once and shows the suspended one", async () => {
    answerSnapshots({ "mac-1": [], "mac-2": [snapshot("Suspended")] });
    expect(renderVmRow(store.vms[1])).toContain(">Stopped<");

    await Promise.all([readMissingSnapshotLists(store.vms), readMissingSnapshotLists(store.vms)]);

    expect(renderVmRow(store.vms[1])).toContain(">Suspended<");
    expect(renderVmRow(store.vms[0])).toContain(">Stopped<");
    expect(render).toHaveBeenCalledTimes(1);
    await readMissingSnapshotLists(store.vms);
    expect(snapshotReads()).toEqual(["mac-1", "mac-2"]);
  });

  it("is not part of loadVms, which every window calls before it knows what it shows", async () => {
    invokeMock.mockImplementation(async (command: string) => (command === "list_vms" ? store.vms : null));
    await loadVms();
    expect(snapshotReads()).toEqual([]);
  });

  it("starts from the Library branch after its first draw, and SheepStation Settings is never a Library", () => {
    // main.ts runs on import, so its order is read from the source; the packaged tour covers the result.
    expect(mainTs).toMatch(
      /await guardLibraryCloseWhileMacsRun\(\);\n\s*render\(\);\n(?:\s*(?:\/\/|void offer).*\n)*\s*void readMissingSnapshotLists\(store\.vms\);/,
    );
    const settingsNamed = mainTs.indexOf('if (initParams.get("appsettings")) {\n    store.currentView = "app-settings";');
    expect(settingsNamed).toBeGreaterThan(-1);
    expect(settingsNamed).toBeLessThan(mainTs.indexOf("store.vms = await loadVms();"));
  });

  it("does not redraw when no Mac is suspended", async () => {
    answerSnapshots({ "mac-1": [], "mac-2": [snapshot("Before upgrade")] });
    await readMissingSnapshotLists(store.vms);
    expect(render).not.toHaveBeenCalled();
  });

  it("leaves a Mac whose list cannot be read as not read, so later checks try again", async () => {
    answerSnapshots({ "mac-1": [] });
    await readMissingSnapshotLists(store.vms);
    expect(store.snapshotsLoadedForVm.has("mac-1")).toBe(true);
    expect(store.snapshotsLoadedForVm.has("mac-2")).toBe(false);
  });

  it("keeps a newer list that arrived while the first read was still waiting", async () => {
    let release: (list: SnapshotSummary[]) => void = () => {};
    invokeMock.mockImplementationOnce(() => new Promise((resolve) => { release = resolve; }));
    const waiting = readMissingSnapshotLists([store.vms[1]]);
    answerSnapshots({ "mac-2": [snapshot("Suspended")] });
    await refreshSnapshotsForVm("mac-2", false);
    release([]);
    await waiting;
    expect(renderVmRow(store.vms[1])).toContain(">Suspended<");
  });

  it("redraws when a Mac that is not selected becomes suspended, or stops being so", async () => {
    answerSnapshots({ "mac-2": [snapshot("Suspended")] });
    await refreshSnapshotsForVm("mac-2");
    expect(render).toHaveBeenCalledTimes(1);
    await refreshSnapshotsForVm("mac-2");
    expect(render).toHaveBeenCalledTimes(1);
    answerSnapshots({ "mac-2": [] });
    await refreshSnapshotsForVm("mac-2");
    expect(render).toHaveBeenCalledTimes(2);
  });
});

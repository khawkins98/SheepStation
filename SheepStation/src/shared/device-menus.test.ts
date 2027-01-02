import libraryActionsTs from "../library/library-actions.ts?raw";
import { beforeAll, describe, expect, it, vi } from "vitest";
import {
  DEVICE_NAMES,
  deviceActivityText,
  deviceMenu,
  deviceMenuItems,
  deviceMenuMechanism,
  deviceSettingsRoute,
  opticalRefusalKey,
  renderDeviceMenuHtml,
  updateConsoleWorkDisk,
} from "./device-menus.ts";
import type { VmProfile } from "./ipc-types.ts";

function mac(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "test.sheepvm",
    name: "Test Mac",
    rom_path: "",
    ram_mb: 256,
    disk_paths: [],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    storage_topology: "native-separate-v1",
    newworld_boot_role: "installed",
    ...over,
  } as VmProfile;
}

const view = {
  running: false,
  hasWorkDisk: false,
  workDiskOnTheMac: false,
  writableVolumesSupported: true,
};

describe("device menus", () => {
  it("opens with an explanation when the drive cannot be used", () => {
    // The whole idea: the menu opens and says why, rather than the parent being disabled so
    // the explanation can never be read. A disabled parent submenu cannot be opened on macOS.
    const items = deviceMenuItems("optical", mac({ machine_target: "oldworld" }), view);
    expect(items[0].explanation).toBe(true);
    expect(items[0].enabled).toBe(false);
    expect(items[0].action).toBeNull();
    expect(items[0].label).toContain("CD/DVD settings");
  });

  it("still lists the verbs it cannot perform, disabled", () => {
    const items = deviceMenuItems("optical", mac({ machine_target: "oldworld" }), view);
    const verbs = items.filter((i) => !i.explanation);
    expect(verbs.map((i) => i.action)).toEqual([
      "insert-runtime-optical",
      "show-catalog",
      "insert-software-folder",
      "insert-guest-tools",
      "eject-runtime-optical",
    ]);
    expect(verbs.every((i) => !i.enabled)).toBe(true);
  });

  it("enables the drive only for an installed native-separate Mac", () => {
    const items = deviceMenuItems("optical", mac(), view);
    expect(items[0].explanation).toBeUndefined();
    expect(items.find((i) => i.action === "insert-runtime-optical")?.enabled).toBe(true);
    expect(items.find((i) => i.action === "show-catalog")?.enabled).toBe(true);
    // Nothing to eject yet.
    expect(items.find((i) => i.action === "eject-runtime-optical")?.enabled).toBe(false);
  });

  it("names the removable disk, not the Work Disk, when the connection is taken", () => {
    const vm = mac({ exchange_disk: "/tmp/x.dsk" });
    expect(opticalRefusalKey(vm)).toBe("opticalExchangeDiskHolds");
    const label = deviceMenuItems("optical", vm, view)[0].label;
    expect(label).toContain("removable disk");
    expect(label.toLowerCase()).not.toContain("work disk");
  });

  it("refuses optical actions up front when UnClassic occupies device 1 while running", () => {
    const runningUnclassic = { ...view, running: true, unclassicDiskAttached: true };
    expect(opticalRefusalKey(mac(), true)).toBe("opticalUnclassicDiskHolds");
    const items = deviceMenuItems("optical", mac({ runtime_optical_media: "/tmp/d.iso" }), runningUnclassic);
    expect(items[0].explanation).toBe(true);
    expect(items[0].label).toContain("UnClassic is using the second disk slot");
    expect(items.filter((i) => !i.explanation).every((i) => !i.enabled)).toBe(true);
    expect(deviceMenuMechanism("optical", mac(), runningUnclassic)).toContain("ATA device 1");

    const stoppedUnclassic = { ...view, running: false, unclassicDiskAttached: true };
    const stoppedItems = deviceMenuItems("optical", mac(), stoppedUnclassic);
    expect(stoppedItems[0].explanation).toBeUndefined();
    expect(stoppedItems.find((i) => i.action === "insert-runtime-optical")?.enabled).toBe(true);

    const dualDriverUnclassic = {
      ...view,
      running: true,
      unclassicDiskAttached: true,
      guestTools: { enabled: true, reason: null },
    };
    const dualItems = deviceMenuItems("optical", mac(), dualDriverUnclassic);
    expect(dualItems.find((i) => i.action === "insert-guest-tools")?.enabled).toBe(true);
    expect(dualItems.find((i) => i.action === "insert-guest-tools")?.label).toBe("Insert SheepStation Disc");
    expect(dualItems.find((i) => i.action === "insert-runtime-optical")?.enabled).toBe(false);

    const transientAttached = deviceMenuItems("optical", mac(), {
      ...view,
      transientDiscAttached: true,
      guestTools: { enabled: false, reason: "already attached" },
    });
    expect(transientAttached.find((i) => i.action === "detach-transient-sheepstation-disc")?.enabled).toBe(true);
  });

  it("keeps the Work Disk independent of the drive being occupied", () => {
    // A Work Disk takes no drive and no connection. A disc in the drive is not a reason to
    // disable it -- coexisting is the measured point of that mechanism.
    const vm = mac({ exchange_disk: "/tmp/x.dsk", runtime_optical_media: "/tmp/d.iso" });
    const items = deviceMenuItems("work-disk", vm, view);
    expect(items.some((i) => i.explanation)).toBe(false);
    expect(items.find((i) => i.action === "work-disk-attach")?.enabled).toBe(true);
    expect(items.find((i) => i.action === "attach-writable-disk-image")?.enabled).toBe(true);
  });

  it("flips the Work Disk label and which verb is live", () => {
    const attached = deviceMenuItems("work-disk", mac(), { ...view, hasWorkDisk: true, workDiskOnTheMac: true });
    expect(attached.find((i) => i.action === "work-disk-attach")?.label).toBe("Attach Work Disk");
    expect(attached.find((i) => i.action === "work-disk-attach")?.enabled).toBe(false);
    expect(attached.find((i) => i.action === "work-disk-detach")?.enabled).toBe(true);
  });

  it("says a Mac that cannot have writable volumes cannot", () => {
    const items = deviceMenuItems("work-disk", mac(), { ...view, writableVolumesSupported: false });
    expect(items).toHaveLength(1);
    expect(items[0].explanation).toBe(true);
  });

  it("explains the shared folder rather than offering a permanently grey verb", () => {
    const running = deviceMenuItems("shared-folder", mac(), { ...view, running: true });
    expect(running[0].explanation).toBe(true);
    expect(running.find((i) => i.action === "pick-setting-extfs")?.enabled).toBe(false);
    const stopped = deviceMenuItems("shared-folder", mac(), view);
    expect(stopped.some((i) => i.explanation)).toBe(false);
    expect(stopped.find((i) => i.action === "pick-setting-extfs")?.enabled).toBe(true);
  });

  it("carries the mechanism alongside the explanation, and nothing when nothing is refused", () => {
    expect(deviceMenuMechanism("optical", mac({ machine_target: "oldworld" }), view))
      .toContain("driver path");
    expect(deviceMenuMechanism("optical", mac(), view)).toBeNull();
    expect(deviceMenuMechanism("work-disk", mac(), view)).toBeNull();
  });

  it("never returns an enabled row without an action", () => {
    const kinds = ["optical", "work-disk", "shared-folder"] as const;
    for (const kind of kinds) {
      for (const v of [view, { ...view, running: true }]) {
        for (const item of deviceMenuItems(kind, mac({ machine_target: "oldworld" }), v)) {
          if (item.enabled) expect(item.action, `${kind}: enabled row with no action`).toBeTruthy();
        }
      }
    }
  });
});

describe("device menus reach their settings", () => {
  const kinds = ["system", "optical", "work-disk", "exchange", "shared-folder"] as const;

  it("ends every device's menu with a route into its settings", () => {
    // A status readout can say what a device is doing; it cannot say what the device IS.
    // Every menu therefore offers the way to the settings that own it.
    for (const kind of kinds) {
      const items = deviceMenu(kind, mac(), view);
      const last = items[items.length - 1];
      expect(last.enabled, `${kind}`).toBe(true);
      expect(last.action, `${kind}`).toBeTruthy();
      expect(last.label, `${kind}`).toMatch(/Settings|Storage & Recovery/);
    }
  });

  it("sends the shared folder somewhere different from the disks", () => {
    expect(deviceSettingsRoute("shared-folder").action).toBe("open-shared-folder-settings");
    expect(deviceSettingsRoute("system").action).toBe("open-system-disk-settings");
    expect(deviceSettingsRoute("work-disk").action).toBe("open-work-disk-settings");
    expect(deviceSettingsRoute("optical").action).toBe("open-optical-settings");
    expect(deviceSettingsRoute("exchange").action).toBe("open-work-disk-settings");
  });

  it("names every device it can be asked about", () => {
    for (const kind of kinds) {
      expect(DEVICE_NAMES[kind]?.length, `${kind}`).toBeGreaterThan(3);
    }
  });

  it("explains rather than offers when a removable disk is absent or in use", () => {
    const none = deviceMenuItems("exchange", mac(), view);
    expect(none[0].explanation).toBe(true);
    const running = deviceMenuItems("exchange", mac({ exchange_disk: "/tmp/x.dsk" }), { ...view, running: true });
    expect(running[0].explanation).toBe(true);
    const stopped = deviceMenuItems("exchange", mac({ exchange_disk: "/tmp/x.dsk" }), view);
    expect(stopped.map((i) => i.action)).toEqual([
      "import-exchange-file",
      "export-exchange-file",
      "disconnect-exchange-disk",
    ]);
  });

  it("offers a system-disk backup only while the Mac is stopped", () => {
    expect(deviceMenuItems("system", mac(), view).find((i) => i.action === "backup-disk")?.enabled).toBe(true);
    const running = deviceMenuItems("system", mac(), { ...view, running: true });
    expect(running.find((i) => i.action === "backup-disk")?.enabled).toBe(false);
    expect(running.some((i) => i.explanation)).toBe(true);
  });
});

describe("a folder is a first-class input", () => {
  it("offers its own door, because the file picker cannot select one", () => {
    // Tauri's dialog exposes `directory` as one-or-the-other, so a single native panel cannot
    // take both. Dropping a folder always worked; the picker silently could not select one.
    const items = deviceMenuItems("optical", mac(), view);
    const folder = items.find((i) => i.action === "insert-software-folder");
    expect(folder).toBeDefined();
    expect(folder?.enabled).toBe(true);
  });

  it("is refused with the rest when the drive cannot be used", () => {
    const items = deviceMenuItems("optical", mac({ machine_target: "oldworld" }), view);
    expect(items.find((i) => i.action === "insert-software-folder")?.enabled).toBe(false);
  });
});

describe("device menu markup for assistive technology", () => {
  beforeAll(() => {
    // The shared escaper delegates to a text node; the same stub the settings suites use.
    vi.stubGlobal("document", {
      createElement: () => {
        let text = "";
        return {
          set textContent(value: string) { text = value; },
          get innerHTML() {
            return text
              .replaceAll("&", "&amp;")
              .replaceAll("<", "&lt;")
              .replaceAll(">", "&gt;")
              .replaceAll('"', "&quot;");
          },
        };
      },
    });
  });

  // An installer-phase 9.2.2 Mac: the optical menu shows an explanation, four disabled verbs,
  // the enabled settings route and the mechanism line -- every row shape at once.
  const installer = mac({ newworld_boot_role: "installer" });
  const rows = () => {
    const html = renderDeviceMenuHtml(
      deviceMenu("optical", installer, view),
      deviceMenuMechanism("optical", installer, view),
      installer.id,
    );
    return html.match(/<(button|div)\b[^>]*>/g) ?? [];
  };

  it("gives every row the menuitem role, so nothing in the menu is a stray button or text", () => {
    const tags = rows();
    expect(tags.length).toBe(8);
    for (const tag of tags) expect(tag).toContain('role="menuitem"');
  });

  it("marks rows that cannot be chosen aria-disabled, and leaves the usable ones alone", () => {
    const tags = rows();
    const disabled = tags.filter((tag) => tag.includes('aria-disabled="true"'));
    // explanation + five refused verbs (Software Library and Insert Guest Tools included) + mechanism
    expect(disabled.length).toBe(7);
    const route = tags.find((tag) => tag.includes('data-action="open-optical-settings"'));
    expect(route).toBeDefined();
    expect(route).not.toContain("disabled");
  });

  it("keeps the hooks openContextMenu and the tour spec rely on", () => {
    const html = rows().join("");
    expect(html).toContain("data-menu-explanation");
    expect(html).toContain(`data-id="${installer.id}"`);
    // Disabled verbs keep the native attribute, which is what keeps them out of the arrow-key
    // focus order (`[data-action]:not([disabled])`).
    expect(html).toContain('data-action="insert-runtime-optical" data-id="test.sheepvm" disabled');
  });

  it("omits the mechanism row when nothing is refused", () => {
    const html = renderDeviceMenuHtml(deviceMenu("optical", mac(), view), null, "x");
    expect(html).not.toContain("context-menu__mechanism");
  });
});

describe("device activity text", () => {
  it("names the state in words, so the lamp's colour is never the only signal", () => {
    expect(deviceActivityText(false, false)).toBe("Idle");
    expect(deviceActivityText(false, true)).toBe("Idle");
    expect(deviceActivityText(true, false)).toBe("Reading");
    expect(deviceActivityText(true, true)).toBe("Writing");
  });
});

describe("Running panel Work Disk poll presentation", () => {
  it("updates the shelf and menus without replacing the live panel", () => {
    const panel = { session: 1 };
    const consoleNodes = new Map<string, unknown>([
      ["[data-console-work-disk-status]", { textContent: "Not created" }],
      [".sdl3-running-panel", panel],
    ]);
    const root = {
      querySelector: vi.fn((selector: string) => consoleNodes.get(selector) ?? null),
    } as unknown as Pick<Document, "querySelector">;
    const diskView = { ...view, running: true, hasWorkDisk: true, workDiskOnTheMac: true };
    const openWorkDiskMenu = {
      items: deviceMenu("work-disk", mac(), { ...diskView, workDiskOnTheMac: false }),
    };
    const syncMacMenu = vi.fn();
    updateConsoleWorkDisk(root, "Mounted", () => {
      openWorkDiskMenu.items = deviceMenu("work-disk", mac(), diskView);
    }, syncMacMenu);
    expect(root.querySelector("[data-console-work-disk-status]")?.textContent).toBe("Mounted");
    expect(root.querySelector(".sdl3-running-panel")).toBe(panel);
    expect(openWorkDiskMenu.items.find((item) => item.action === "work-disk-detach")?.enabled).toBe(true);
    expect(openWorkDiskMenu.items.find((item) => item.action === "work-disk-attach")?.enabled).toBe(false);
    expect(syncMacMenu).toHaveBeenCalledOnce();
  });

  it("uses the shelf and attached Work Disk menu path for a live Library poll", () => {
    const start = libraryActionsTs.indexOf("const before = JSON.stringify(writableVolumesFor(vmId));");
    const poll = libraryActionsTs.slice(start, libraryActionsTs.indexOf("export function openContextMenu(", start));
    expect(poll).toContain('store.currentView === "library" && vm && store.runningVmIds.has(vmId)');
    expect(poll).toContain('document.querySelector(".sdl3-running-panel")');
    expect(poll).toContain("updateConsoleWorkDisk(document, workDiskStatusText(vm, true)");
    expect(poll).toContain("menu.refresh(menu.html())");
    expect(poll).toMatch(/\}, \(\) => void store\.hooks\.syncMacMenu\(\)\);\s*\} else \{\s*store\.requestRender\(\);/);
    expect(libraryActionsTs).toContain('if (kind === "work-disk") store.openWorkDiskMenu = { vmId, html, refresh };');
  });

  it("unifies closeActiveContextMenu and cancels pending 0ms click timers across openContextMenu and showVmActionsMenu", () => {
    const openStart = libraryActionsTs.indexOf("export function openContextMenu(");
    const openBody = libraryActionsTs.slice(openStart, libraryActionsTs.indexOf("export function showDeviceMenu(", openStart));
    expect(openBody).toContain("store.closeActiveContextMenu?.(false);");
    expect(openBody).toContain("clearTimeout(armDismissTimer);");
    expect(openBody).toContain("store.closeActiveContextMenu = closeMenu;");

    const vmStart = libraryActionsTs.indexOf("export function showVmActionsMenu(");
    const vmBody = libraryActionsTs.slice(vmStart, libraryActionsTs.indexOf("export async function selectLibraryMacWithoutBoot(", vmStart));
    expect(vmBody).toContain("if (store.closeActiveContextMenu) store.closeActiveContextMenu(false);");
    expect(vmBody).toContain("clearTimeout(armDismissTimer);");
    expect(vmBody).toContain("store.closeActiveContextMenu = closeMenu;");
    expect(libraryActionsTs).not.toContain("closeActiveVmActionsMenu");
  });
});

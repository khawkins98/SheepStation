import { beforeAll, describe, expect, it, vi } from "vitest";
import type { VmProfile } from "../shared/ipc-types.ts";
import { getPref, getPrefs } from "./prefs-cache.ts";
import { hardwareSummary, renderHardwarePage } from "./hardware-pages.ts";
import type { SettingsRenderContext } from "./sections.ts";
import type { GuestToolsStatus } from "../shared/guest-tools.ts";

vi.mock("./prefs-cache.ts", () => ({ getPref: vi.fn(() => ""), getPrefs: vi.fn(() => []) }));
beforeAll(() => {
  vi.stubGlobal("document", { createElement: () => {
    let value = "";
    return { set textContent(text: string) { value = text; }, get innerHTML() { return value.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;"); } };
  } });
});
const mac: VmProfile = { id: "fixture.sheepvm", name: "<test>", rom_path: "", ram_mb: 256,
  disk_paths: [], cd_path: "", screen: "win/800/600", machine_target: "newworld", ati_graphics: true };
const context: SettingsRenderContext = { developerTools: false, mediaCheck: null, backups: new Map(), debugEnvVars: () => ({}), discLabelFor: path => path, writableVolumes: null };
const page = (key: string, running = false) => renderHardwarePage(mac, running, key, context);

describe("focused hardware editors", () => {
  it("offers Guest Tools in CD/DVD Settings with shared readiness and update reasons", () => {
    const installed = { ...mac, storage_topology: "native-separate-v1" as const, newworld_boot_role: "installed" as const };
    const status: GuestToolsStatus = {
      available: true, unavailableReason: null, volumeName: "SheepStation Guest Tools",
      discVersion: 2, components: [], updateAvailable: false, seenDiscVersion: null,
      updatedComponents: [], holdingOlderDisc: false,
    };
    const optical = (vm = installed, running = true, guestTools = status) =>
      renderHardwarePage(vm, running, "optical", { ...context, guestTools });
    expect(optical()).toContain('data-action="insert-guest-tools"');
    expect(optical()).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    for (const html of [
      optical({ ...installed, runtime_optical_media: "/tmp/current.iso" }),
      optical(installed, false),
      optical({ ...installed, exchange_disk: "/tmp/exchange.dsk" }),
      renderHardwarePage({ ...installed, machine_target: "oldworld" }, true, "optical", { ...context, guestTools: status }),
      optical(installed, true, { ...status, available: false, unavailableReason: "Disc unavailable in this build" }),
      renderHardwarePage(installed, true, "optical", context),
      renderHardwarePage(installed, true, "optical", { ...context, guestTools: null }),
    ]) {
      expect(html).toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
      expect(html).toContain('id="guest-tools-reason"');
    }
    expect(optical({ ...installed, runtime_optical_media: "/tmp/current.iso" })).toContain("Eject the current disc first.");
    expect(optical(installed, true, { ...status, updateAvailable: true })).toContain('id="guest-tools-update"');
  });

  it("keeps identity, memory and PRAM edits on distinct pages", () => {
    expect(page("general")).toContain('id="setting-name"');
    expect(page("general")).toContain("&lt;test&gt;");
    expect(page("general")).not.toContain('id="setting-ram"');
    expect(page("general")).not.toContain('id="setting-native-nvram"');
    expect(page("memory")).toContain('id="setting-guest-vm"');
    expect(page("pram")).toContain('id="setting-native-nvram"');
  });
  it("does not offer unsupported RAM sizes or unlocked runtime VM edits", () => {
    expect(page("memory")).not.toMatch(/id="setting-ram"[^>]*disabled/);
    for (const ram of [64, 128, 512]) expect(page("memory")).toMatch(new RegExp(`value="${ram}"[^>]*disabled`));
    expect(page("memory")).toMatch(/value="512"[^>]*disabled/);
    const eligible = { ...mac, storage_topology: "native-separate-v1", newworld_boot_role: "installed", system_disk: "/managed/system.dsk", media_rom: { family: "v02.28" } } as VmProfile;
    expect(renderHardwarePage(eligible, false, "memory", context)).not.toMatch(/value="512"[^>]*disabled/);
    expect(page("memory", true)).not.toMatch(/id="setting-ram"[^>]*disabled/);
    expect(page("memory", true)).toMatch(/id="setting-guest-vm"[^>]*disabled/);
    expect(page("memory", true)).toContain("Shut down");
  });
  it("locks Virtual Memory on for unqualified non-256 sizes, 64 MB, and New Classic, while allowing Coherent 128/256/512 MB", () => {
    for (const ram of [64, 128, 512]) {
      const vm = { ...mac, ram_mb: ram };
      expect(renderHardwarePage(vm, false, "memory", context)).toMatch(/value="on"[^>]*disabled/);
    }
    const eligible = { ...mac, storage_topology: "native-separate-v1", newworld_boot_role: "installed", system_disk: "/managed/system.dsk", media_rom: { family: "v02.28" } } as VmProfile;
    expect(renderHardwarePage({ ...eligible, ram_mb: 64 }, false, "memory", context)).toMatch(/value="on"[^>]*disabled/);
    for (const ram of [128, 256, 512]) {
      expect(renderHardwarePage({ ...eligible, ram_mb: ram }, false, "memory", context)).not.toMatch(/value="on"[^>]*disabled/);
    }
    expect(renderHardwarePage({ ...eligible, system_architecture: "newclassic", ram_mb: 128 }, false, "memory", context)).toMatch(/value="on"[^>]*disabled/);
    expect(page("memory")).not.toMatch(/value="on"[^>]*disabled/);
    expect(renderHardwarePage({ ...mac, machine_target: "oldworld", ram_mb: 64 }, false, "memory", context))
      .not.toContain('id="setting-guest-vm"');
  });
  it("keeps unsafe shared-folder and clipboard changes locked while running", () => {
    expect(page("shared-folder", true)).toMatch(/data-action="pick-setting-extfs" disabled/);
    expect(page("shared-folder", true)).toMatch(/id="setting-noclipboard" disabled/);
    expect(page("shared-folder", true)).toContain("change or delete");
    expect(page("shared-folder", true)).toContain('data-action="add-extfs-root"');
    expect(page("shared-folder", true)).toContain('data-action="add-extfs-root-ro"');
    expect(page("shared-folder", true)).not.toMatch(/data-action="add-extfs-root" disabled/);
  });

  it("renders additional shared folders and multi-root summary accurately", () => {
    vi.mocked(getPref).mockImplementation((key: string) => (key === "extfs" ? "false" : ""));
    vi.mocked(getPrefs).mockImplementation((key: string) =>
      key === "extfs_root" ? ["/tmp/DropBox", "ro:Music=/Users/x/Music"] : []
    );
    try {
      const html = page("shared-folder", true);
      expect(html).toContain("DropBox");
      expect(html).toContain("Music");
      expect(html).toContain("Read-only");
      expect(html).toContain('data-action="remove-extfs-root"');
      expect(html).not.toMatch(/data-action="remove-extfs-root"[^>]*disabled/);
      expect(hardwareSummary(mac, "shared-folder")).toBe("2 folders");
    } finally {
      vi.mocked(getPref).mockReturnValue("");
      vi.mocked(getPrefs).mockReturnValue([]);
    }
  });
  it("keeps installer-only optical profiles on their existing recovery route", () => {
    expect(page("optical")).not.toContain('data-action="insert-runtime-optical"');
    expect(page("optical")).not.toContain('data-action="show-catalog"');
    expect(page("optical")).not.toContain('data-action="show-classic-software"');
    expect(page("optical")).toContain('data-section="system-disk"');
    const installed: VmProfile = { ...mac, storage_topology: "native-separate-v1",
      newworld_boot_role: "installed", system_disk: "/managed/system.dsk", disk_paths: ["/managed/system.dsk"] };
    const opticalHtml = renderHardwarePage(installed, false, "optical", context);
    expect(opticalHtml).toContain('data-action="show-catalog"');
    expect(opticalHtml).toContain("Software Library…");
    expect(opticalHtml).not.toContain('data-action="show-classic-software"');
  });
  it("puts managed disk operations on their owning pages and preserves runtime locks", () => {
    const installed: VmProfile = { ...mac, storage_topology: "native-separate-v1",
      newworld_boot_role: "installed", system_disk: "/managed/system.dsk", disk_paths: ["/managed/system.dsk"] };
    const render = (section: string, running = false) => renderHardwarePage(installed, running, section, context);
    expect(render("system-disk")).toContain("/managed/system.dsk");
    expect(render("system-disk")).toContain('data-section="storage"');
    expect(render("system-disk")).not.toContain('data-action="create-exchange-disk"');
    expect(render("work-disk")).toContain('data-action="create-work-disk"');
    expect(render("work-disk")).toContain('data-action="import-removable-disk"');
    expect(render("work-disk", true)).toMatch(/data-action="import-removable-disk"[^>]*disabled/);
    expect(render("storage")).toContain('data-action="backup-disk"');
    expect(render("storage", true)).toMatch(/data-action="backup-disk" disabled/);
    expect(render("storage")).not.toContain('data-action="insert-runtime-optical"');
    expect(render("storage")).not.toContain('data-action="create-work-disk"');
    expect(render("storage")).not.toContain('data-action="boot-installer-again"');
    expect(render("storage")).toContain("Choose Installer for Next Start…");
    const repairable = { ...installed, installer_media: "/installer.iso" };
    expect(renderHardwarePage(repairable, false, "storage", context)).toContain('data-action="boot-installer-again"');
    expect(renderHardwarePage(repairable, true, "storage", context)).not.toContain('data-action="boot-installer-again"');
  });

  it("describes a disconnected shared folder as None instead of a stored boolean", () => {
    vi.mocked(getPref).mockReturnValue("false");
    try { expect(hardwareSummary(mac, "shared-folder")).toBe("None"); }
    finally { vi.mocked(getPref).mockReturnValue(""); }
  });

  it("uses discLabelFor in optical summary so staged cache filenames do not leak", () => {
    const withDisc: VmProfile = {
      ...mac,
      runtime_optical_media: "/Users/x/Library/Application Support/SheepStation/staged/deadbeef.img",
    };
    expect(hardwareSummary(withDisc, "optical", () => "Glider PRO")).toBe("Glider PRO");
    expect(hardwareSummary(mac, "optical", () => "Glider PRO")).toBe("No disc");
  });

  it("omits inert vm.screen on ATI displays and formats Default Display", () => {
    const ati = { ...mac, screen: "win/1280/720", ati_graphics: true };
    expect(hardwareSummary(ati, "display")).toBe("ATI Rage 128 Pro");
    expect(hardwareSummary(ati, "display")).not.toContain("1280");
    const r100 = { ...mac, screen: "win/1280/720", ati_graphics: false, r100_graphics: true };
    expect(hardwareSummary(r100, "display")).toBe("ATI Radeon R100 · 640 × 480");
    expect(hardwareSummary(r100, "display")).not.toContain("1280");
    const def = { ...mac, screen: "win/1024/768", ati_graphics: false, r100_graphics: false };
    expect(hardwareSummary(def, "display")).toBe("1024 × 768");
  });

  it("includes Virtual Memory choice in memory summary, New Classic in advanced, and Internet (NAT) in network", () => {
    expect(hardwareSummary(mac, "memory")).toBe("256 MB · Follow Mac OS");
    expect(hardwareSummary({ ...mac, guest_virtual_memory: true }, "memory")).toBe("256 MB · Virtual Memory On");
    expect(hardwareSummary({ ...mac, guest_virtual_memory: false }, "memory")).toBe("256 MB · Virtual Memory Off");
    expect(hardwareSummary({ ...mac, machine_target: "oldworld" }, "memory")).toBe("256 MB");

    expect(hardwareSummary(mac, "advanced")).toBe("");
    expect(hardwareSummary({ ...mac, system_architecture: "newclassic" }, "advanced")).toBe("New Classic");

    vi.mocked(getPref).mockImplementation((key: string) => (key === "ether" ? "slirp" : ""));
    try {
      expect(hardwareSummary(mac, "network")).toBe("Internet (NAT)");
      expect(hardwareSummary(mac, "network")).not.toContain("Shared (NAT)");
    } finally {
      vi.mocked(getPref).mockReturnValue("");
    }
  });

  it("renders the Reset PRAM note and aria-describedby on the PRAM page", () => {
    const withNvram: VmProfile = { ...mac, native_nvram_device: "a".repeat(32) };
    const stopped = renderHardwarePage(withNvram, false, "pram", context);
    expect(stopped).toMatch(/data-action="reset-native-nvram"[^>]*aria-describedby="native-nvram-reset-note"/);
    expect(stopped).toContain('id="native-nvram-reset-note">Archives the saved PRAM and starts fresh.');
    const running = renderHardwarePage(withNvram, true, "pram", context);
    expect(running).toMatch(/data-action="reset-native-nvram"[^>]*aria-describedby="native-nvram-reset-note" disabled/);
    expect(running).toContain('id="native-nvram-reset-note">Shut down this Mac to reset PRAM.');
    expect(page("pram")).not.toContain('data-action="reset-native-nvram"');
  });

  it("shows NewWorld automatic ROM source and override on Compatibility while stopped", () => {
    expect(page("compatibility")).toContain("Automatic from the selected boot CD or system disk");
    expect(page("compatibility")).toContain('data-action="pick-setting-rom"');
    const overridden: VmProfile = { ...mac, rom_override: '/ROM & "chosen".rom' };
    const stopped = renderHardwarePage(overridden, false, "compatibility", context);
    expect(stopped).toContain("/ROM &amp; &quot;chosen&quot;.rom");
    expect(stopped).toContain('data-action="clear-setting-rom-override"');
    const live = renderHardwarePage(overridden, true, "compatibility", context);
    expect(live).toMatch(/data-action="pick-setting-rom" disabled/);
    expect(live).toMatch(/data-action="clear-setting-rom-override" disabled/);
  });

  it("names no internal Virtual Memory receipt strings on everyday pages even mid-run", () => {
    const midRun: SettingsRenderContext = {
      ...context,
      guestVmRuntimeStatus: {
        runId: 1, requested: true, observed: true, vmState: "hybrid", observation: "[XLATE] VM-SHADOW DECLINED",
      },
    };
    for (const p of ["general", "memory"]) {
      const html = renderHardwarePage(mac, true, p, midRun);
      for (const internal of ["publication", "launch pair", "#1897", "NW-VM-SHADOW", "XLATE", "forced-zero"]) {
        expect(html).not.toContain(internal);
      }
    }
  });

});

describe("Guest Services", () => {
  const diskService = { token: "run", runtime: false, updates: false, depot: false, ready: true, mode: "info" as const, report: "/private/<report>" };
  it("limits private downloads to a configured, ready Mac with no service disc", () => {
    const page = (changes: Partial<typeof diskService> & { private_updates?: boolean }) =>
      renderHardwarePage(mac, true, "guest-services", { ...context, diskService: { ...diskService, ...changes } });
    for (const action of ["guest-updates-download", "guest-updates-cached"]) {
      expect(page({})).not.toContain(action);
      expect(page({ private_updates: true })).toContain(action);
      expect(page({ private_updates: true, ready: false })).not.toContain(action);
      expect(page({ private_updates: true, updates: true })).not.toContain(action);
    }
  });
  it("only offers access after a live handshake", () => {
    for (const [running, ready] of [[false, true], [true, false]]) {
      const html = renderHardwarePage(mac, running, "guest-services", { ...context, diskService: { ...diskService, ready } });
      expect(html).not.toContain("guest-updates-insert");
      expect(html).not.toContain("guest-runtime-insert");
      expect(html).not.toContain("guest-disk-access");
      expect(html).not.toContain("guest-disk-save");
    }
  });
  it("shows whole-guest scope and allows recovery even after revocation", () => {
    const html = renderHardwarePage(mac, true, "guest-services", { ...context, diskService: { ...diskService, mode: "off" } });
    expect(html).toContain("every app");
    expect(html).toContain("guest-depot-insert");
    expect(html).toContain("guest-updates-insert");
    expect(html).toContain("guest-runtime-insert");
    const runtime = renderHardwarePage(mac, true, "guest-services",
      { ...context, diskService: { ...diskService, runtime: true } });
    expect(runtime).toContain("guest-runtime-eject");
    expect(runtime).toContain("Sheep Workshop → System Updates");
    expect(runtime).toContain("Open Installer");
    expect(runtime).not.toContain("guest-updates-insert");
    expect(runtime).not.toContain("guest-depot-insert");
    const updates = renderHardwarePage(mac, true, "guest-services",
      { ...context, diskService: { ...diskService, updates: true } });
    expect(updates).toContain("guest-updates-eject");
    expect(updates).toContain("Keep SheepPkg and Packages beside Sheep Update");
    expect(updates).toContain("Click Update Now");
    expect(updates).not.toContain("guest-depot-insert");
    const mounted = renderHardwarePage(mac, true, "guest-services",
      { ...context, diskService: { ...diskService, mode: "off", depot: true } });
    expect(mounted).toContain("guest-depot-eject");
    expect(mounted).not.toContain("guest-depot-insert");
    expect(html).toContain('aria-pressed="true" data-action="guest-disk-access" data-mode="off"');
    expect(html).toContain("guest-disk-save");
    expect(html).not.toContain("<report>");
    expect(html).toContain("&lt;report&gt;");
  });
});

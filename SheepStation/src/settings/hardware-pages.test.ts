import { beforeAll, describe, expect, it, vi } from "vitest";
import type { VmProfile } from "../shared/ipc-types.ts";
import { getPref, getPrefs } from "./prefs-cache.ts";
import { hardwareSummary, renderHardwarePage } from "./hardware-pages.ts";
import { renderSheepAppsEntry } from "./guest-services.ts";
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
  it("shows a configured startup installer through installer mode and clears the label for target startup", () => {
    const installer: VmProfile = {
      ...mac,
      storage_topology: "native-separate-v1",
      newworld_boot_role: "installer",
      installer_media: "/media/Mac OS 9.2.2.iso",
    };
    const label = "Startup disc · Mac OS 9.2.2.iso";
    const opticalContext = { ...context, discLabelFor: () => "Mac OS 9.2.2.iso" };
    expect(hardwareSummary(installer, "optical")).toBe(label);
    expect(renderHardwarePage(installer, true, "optical", opticalContext)).toContain(label);

    const target: VmProfile = { ...installer, newworld_boot_role: "target-pending" };
    expect(hardwareSummary(target, "optical")).toBe("No disc");
    expect(renderHardwarePage(target, true, "optical", opticalContext)).toContain("No disc inserted");
  });

  it("offers SheepStation Disc in CD/DVD Settings with shared readiness and update reasons", () => {
    const installed = { ...mac, storage_topology: "native-separate-v1" as const, newworld_boot_role: "installed" as const };
    const status: GuestToolsStatus = {
      available: true, unavailableReason: null, volumeName: "SheepStation",
      discVersion: 2, components: [], updateAvailable: false, seenDiscVersion: null,
      updatedComponents: [], holdingOlderDisc: false,
    };
    const optical = (vm = installed, running = true, guestTools = status, transientDiscAttached = false) =>
      renderHardwarePage(vm, running, "optical", { ...context, guestTools, transientDiscAttached });
    expect(optical()).toContain('data-action="insert-guest-tools"');
    expect(optical()).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    // Occupied slot 1 still enables Insert SheepStation Disc via .Disk fallback on Coherent NewWorld.
    expect(optical({ ...installed, runtime_optical_media: "/tmp/current.iso" })).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    expect(optical({ ...installed, exchange_disk: "/tmp/exchange.dsk" })).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    for (const html of [
      optical({ ...installed, runtime_optical_media: "/tmp/guest-tools/sheepstation-guest-tools-2.img" }),
      optical(installed, true, status, true),
      optical(installed, false),
      renderHardwarePage({ ...installed, machine_target: "oldworld" }, true, "optical", { ...context, guestTools: status }),
      optical(installed, true, { ...status, available: false, unavailableReason: "Disc unavailable in this build" }),
      renderHardwarePage(installed, true, "optical", context),
      renderHardwarePage(installed, true, "optical", { ...context, guestTools: null }),
    ]) {
      expect(html).toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
      expect(html).toContain('id="guest-tools-reason"');
    }
    expect(optical(installed, true, status, true)).toContain('data-action="detach-transient-sheepstation-disc"');
    expect(optical({ ...installed, runtime_optical_media: "/tmp/guest-tools/sheepstation-guest-tools-2.img" })).toContain("already attached");
    expect(optical(installed, true, { ...status, updateAvailable: true })).toContain('id="guest-tools-update"');
  });

  it("disables Guest Services disc inserts when UnClassic occupies device 1", () => {
    const installed = { ...mac, storage_topology: "native-separate-v1" as const, newworld_boot_role: "installed" as const };
    const busyHtml = renderHardwarePage(installed, true, "guest-services", {
      ...context,
      diskService: {
        token: "tok",
        ready: true,
        mode: "off",
        report: null,
        depot: false,
        updates: false,
        runtime: false,
        unclassic_disk_attached: true,
      },
    });
    expect(busyHtml).toMatch(/data-action="guest-updates-insert"[^>]*disabled/);
    expect(busyHtml).toMatch(/data-action="guest-runtime-insert"[^>]*disabled/);
    expect(busyHtml).toMatch(/data-action="guest-depot-insert"[^>]*disabled/);
    expect(busyHtml).toContain("UnClassic is using the second disk slot for this run.");
  });

  it("keeps identity, memory and PRAM edits on distinct pages", () => {
    expect(page("general")).toContain('id="setting-name"');
    expect(page("general")).toContain("&lt;test&gt;");
    expect(page("general")).not.toContain('id="setting-ram"');
    expect(page("general")).not.toContain('id="setting-native-nvram"');
    expect(page("memory")).toContain('<p class="settings-editor-purpose">Memory is reserved for this Mac when it starts.</p>');
    expect(page("memory")).toContain('id="setting-guest-vm"');
    expect(page("pram")).toContain('id="setting-native-nvram"');
  });
  it("does not offer unsupported RAM sizes or unlocked runtime VM edits", () => {
    expect(page("memory")).not.toMatch(/id="setting-ram"[^>]*disabled/);
    for (const ram of [64, 128, 512]) expect(page("memory")).toMatch(new RegExp(`value="${ram}"[^>]*disabled`));
    expect(page("memory")).toMatch(/value="512"[^>]*disabled/);
    const eligible = { ...mac, storage_topology: "native-separate-v1", newworld_boot_role: "installed", system_disk: "/managed/system.dsk", media_rom: { family: "v02.28" } } as VmProfile;
    const qualifiedPolicies: import("../shared/ipc-types.ts").VmPoliciesDto = {
      ram: {
        sizes: [64, 128, 256, 512, 768, 1024].map((mb) => ({
          mb,
          available: true,
          unavailableReason: null,
          requiresQualifiedConfig: mb !== 256,
          supportsVmOn: [128, 256, 512, 768].includes(mb),
        })),
        baseUnavailableReason: null,
        helpText: "256 MB is the default.",
        requires256MbForArchChange: false,
        guestVm: { choice: "auto", onAvailable: true, onUnavailableReason: null, helpText: "VM help" },
      },
      architecture: {
        visible: true,
        effective: "coherent",
        choices: [],
        newclassicUnavailableReason: null,
        requires256MbForChange: false,
        snapshot: { visible: false, canRevert: false, canDelete: false, takenAt: null },
      },
    };
    expect(renderHardwarePage(eligible, false, "memory", { ...context, vmPolicies: qualifiedPolicies })).not.toMatch(/value="512"[^>]*disabled/);
    expect(page("memory", true)).not.toMatch(/id="setting-ram"[^>]*disabled/);
    expect(page("memory", true)).toMatch(/id="setting-guest-vm"[^>]*disabled/);
    expect(page("memory", true)).toContain("Shut down");
  });
  it("renders backend Virtual Memory availability across 64 MB, New Classic, and Coherent 128/256/512 MB", () => {
    const blockedPolicy: import("../shared/ipc-types.ts").VmPoliciesDto = {
      ram: {
        sizes: [{ mb: 256, available: true, unavailableReason: null, requiresQualifiedConfig: false, supportsVmOn: true }],
        baseUnavailableReason: null,
        helpText: "",
        requires256MbForArchChange: false,
        guestVm: { choice: "auto", onAvailable: false, onUnavailableReason: "Not available", helpText: "Blocked" },
      },
      architecture: {
        visible: true,
        effective: "coherent",
        choices: [],
        newclassicUnavailableReason: null,
        requires256MbForChange: false,
        snapshot: { visible: false, canRevert: false, canDelete: false, takenAt: null },
      },
    };
    const allowedPolicy: import("../shared/ipc-types.ts").VmPoliciesDto = {
      ...blockedPolicy,
      ram: {
        ...blockedPolicy.ram,
        guestVm: { choice: "auto", onAvailable: true, onUnavailableReason: null, helpText: "Allowed" },
      },
    };
    const eligible = { ...mac, storage_topology: "native-separate-v1", newworld_boot_role: "installed", system_disk: "/managed/system.dsk", media_rom: { family: "v02.28" } } as VmProfile;
    expect(renderHardwarePage({ ...eligible, ram_mb: 64 }, false, "memory", { ...context, vmPolicies: blockedPolicy })).toMatch(/value="on"[^>]*disabled/);
    for (const ram of [128, 256, 512]) {
      expect(renderHardwarePage({ ...eligible, ram_mb: ram }, false, "memory", { ...context, vmPolicies: allowedPolicy })).not.toMatch(/value="on"[^>]*disabled/);
    }
    expect(renderHardwarePage({ ...eligible, system_architecture: "newclassic", ram_mb: 128 }, false, "memory", { ...context, vmPolicies: blockedPolicy })).toMatch(/value="on"[^>]*disabled/);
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

  it("omits inert vm.screen on ATI displays and formats Default and SheepStation Display", () => {
    const ati = { ...mac, screen: "win/1280/720", ati_graphics: true };
    expect(hardwareSummary(ati, "display")).toBe("ATI Rage 128 Pro");
    expect(hardwareSummary(ati, "display")).not.toContain("1280");
    const r100 = { ...mac, screen: "win/1280/720", ati_graphics: false, r100_graphics: true };
    expect(hardwareSummary(r100, "display")).toBe("ATI Radeon R100 · 640 × 480");
    expect(hardwareSummary(r100, "display")).not.toContain("1280");
    const def = { ...mac, screen: "win/1024/768", ati_graphics: false, r100_graphics: false };
    expect(hardwareSummary(def, "display")).toBe("1024 × 768");
    expect(hardwareSummary({ ...def, hosted_opengl: true }, "display")).toBe("1024 × 768 · Hosted OpenGL");
    const ss = {
      ...mac,
      screen: "win/1024/768",
      ati_graphics: false,
      r100_graphics: false,
      graphics_adapter: "sheepstation" as const,
    };
    expect(hardwareSummary(ss, "display")).toBe("1024 × 768 · SheepStation Display");
    expect(hardwareSummary({ ...ss, hosted_opengl: true }, "display")).toBe("1024 × 768 · SheepStation Display · Hosted OpenGL");
  });

  it("offers Hosted OpenGL Preview on Display and Guest Tools notes on Optical for Standard and SheepStation Display", () => {
    const installedBase: VmProfile = {
      ...mac,
      storage_topology: "native-separate-v1",
      newworld_boot_role: "installed",
      ati_graphics: false,
      r100_graphics: false,
    };
    const installedSs: VmProfile = { ...installedBase, graphics_adapter: "sheepstation" };
    expect(renderHardwarePage(installedBase, false, "display", context)).toContain('id="setting-hosted-opengl"');
    expect(renderHardwarePage(installedSs, false, "display", { ...context, developerTools: true }))
      .toContain('id="setting-hosted-opengl"');
    expect(renderHardwarePage({ ...installedBase, ati_graphics: true }, false, "display", context))
      .not.toContain('id="setting-hosted-opengl"');
    expect(renderHardwarePage({ ...installedBase, r100_graphics: true }, false, "display", context))
      .not.toContain('id="setting-hosted-opengl"');

    const glToolStatus = (applies: boolean): GuestToolsStatus => ({
      available: true,
      unavailableReason: null,
      volumeName: "SheepStation Guest Tools",
      discVersion: 13,
      components: [{
        id: "hosted-opengl",
        name: "Hosted OpenGL Preview",
        version: 1,
        description: "Reversible SheepRazor 0.2.2 OpenGL setup by Isaac Braud.",
        folder: "Hosted OpenGL",
        instructions: "Run Install Hosted OpenGL or Restore Apple OpenGL.",
        guideUrl: null,
        applies,
        note: applies ? null : "Choose Standard Display or SheepStation Display in Display settings to use it.",
        wizardOrder: 75,
        wizardDefault: false,
        wizardEntry: "Install Hosted OpenGL",
        wizardMode: "run",
      }],
      updateAvailable: false,
      seenDiscVersion: null,
      updatedComponents: [],
      holdingOlderDisc: false,
    });
    const ssOptical = renderHardwarePage(installedSs, true, "optical", {
      ...context,
      guestTools: glToolStatus(true),
    });
    expect(ssOptical).toContain("Hosted OpenGL Preview:");
    expect(ssOptical).not.toContain("Choose Standard Display or SheepStation Display");
    const atiOptical = renderHardwarePage({ ...installedBase, ati_graphics: true }, true, "optical", {
      ...context,
      guestTools: glToolStatus(false),
    });
    expect(atiOptical).toContain("Choose Standard Display or SheepStation Display");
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

  // The list row and the select are two views of one choice. Each case: what the row says, what
  // the select shows, and a sentence that must be on the page.
  const nvramMac: VmProfile = { ...mac, storage_topology: "native-separate-v1", os_target: "macos922",
    media_rom: { family: "v02.28" } as VmProfile["media_rom"] };
  const bound = { native_nvram_device: "a".repeat(32) };
  const offNew = "Turning it on gives this Mac its own PRAM";
  it.each<[string, Partial<VmProfile>, string, "on" | "off", string]>([
    ["a Mac with its own PRAM", bound, "Remembered", "on", "this Mac keeps PRAM settings"],
    ["a Mac nobody has decided about", {}, "On from next start", "on", "On from the next start"],
    ["a New Classic Mac nobody has decided about", { system_architecture: "newclassic" },
      "On in Coherent Memory", "on", "at its first start in Coherent Memory"],
    ["a New Classic Mac that has its own PRAM", { native_nvram_device: "a".repeat(32), system_architecture: "newclassic" },
      "On in Coherent Memory", "on", "are kept, and come back when it starts in Coherent Memory"],
    ["a Spare Mac without PRAM", { disposable: true }, "Off", "off", offNew],
    ["a Mac its user said no for", { native_nvram_disabled: true }, "Off", "off", offNew],
    ["the same in New Classic", { native_nvram_disabled: true, system_architecture: "newclassic" }, "Off", "off", offNew],
    ["a Mac switched off later", { ...bound, native_nvram_disabled: true }, "Off", "off", "come back if you turn it on again"],
    ["a Mac that cannot have it", { os_target: "macos921" }, "Unavailable", "off", "Unavailable. It is available only"],
  ])("says the same about PRAM in the list and on the page: %s", (_name, fields, row, selected, sentence) => {
    const vm: VmProfile = { ...nvramMac, ...fields };
    const html = renderHardwarePage(vm, false, "pram", context);
    expect(hardwareSummary(vm, "pram")).toBe(row);
    expect(html).toContain(`<option value="${selected}" selected>`);
    expect(html.match(/ selected>/g)).toHaveLength(1);
    expect(html).toContain(sentence);
    // "From the next start" is a promise, and only an ordinary start keeps it.
    expect(html.includes("from the next start")).toBe(row === "On from next start");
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

  it("offers UnClassic on existing eligible installed 9.2.2 Macs in its dedicated page when runtime is available", () => {
    const installed922: VmProfile = {
      ...mac,
      storage_topology: "native-separate-v1",
      os_target: "macos922",
      newworld_boot_role: "installed",
    };
    const generalHtml = renderHardwarePage(installed922, false, "general", {
      ...context,
      unclassicRuntimeAvailable: true,
    });
    expect(generalHtml).not.toContain('id="setting-unclassic"');
    expect(generalHtml).not.toContain("open-app-settings");

    const html = renderHardwarePage(installed922, false, "unclassic", {
      ...context,
      unclassicRuntimeAvailable: true,
    });
    expect(html).toContain('id="setting-unclassic"');
    expect(html).toContain('type="checkbox"');
    expect(html).toContain('role="switch"');
    expect(html).not.toContain("<select");
    expect(html).not.toMatch(/id="setting-unclassic"[^>]*checked/);
    expect(html).toContain("Linux starts on demand");
    expect(html).toContain("The UnClassic volume uses the second disk slot");
    expect(html).not.toContain("Gallery");

    const checkedHtml = renderHardwarePage(
      { ...installed922, unclassic: { enabled: true, token: "t", host_home: "/tmp" } } as VmProfile,
      false,
      "unclassic",
      { ...context, unclassicRuntimeAvailable: true },
    );
    expect(checkedHtml).toMatch(/id="setting-unclassic"[^>]*checked/);
    expect(hardwareSummary(installed922, "unclassic", (p) => p, true)).toBe("Off");
    expect(
      hardwareSummary(
        { ...installed922, unclassic: { enabled: true, token: "t", host_home: "/tmp" } } as VmProfile,
        "unclassic",
        (p) => p,
        true,
      ),
    ).toBe("On");

    const runningHtml = renderHardwarePage(installed922, true, "unclassic", {
      ...context,
      unclassicRuntimeAvailable: true,
    });
    expect(runningHtml).toMatch(/id="setting-unclassic"[^>]*disabled/);
    expect(runningHtml).toContain("Shut down this Mac to change UnClassic.");

    const ram64: VmProfile = { ...installed922, ram_mb: 64 };
    const lowRamHtml = renderHardwarePage(ram64, false, "unclassic", {
      ...context,
      unclassicRuntimeAvailable: true,
    });
    expect(lowRamHtml).not.toContain('id="setting-unclassic"');
    expect(lowRamHtml).toContain("at least 128 MB of Mac Memory");
    expect(lowRamHtml).toContain('data-section="memory"');
    expect(hardwareSummary(ram64, "unclassic", (p) => p, true)).toBe("Needs 128 MB");

    const ram64Enabled: VmProfile = {
      ...ram64,
      unclassic: { enabled: true, token: "t", host_home: "/tmp" },
    } as VmProfile;
    const lowRamEnabledHtml = renderHardwarePage(ram64Enabled, false, "unclassic", {
      ...context,
      unclassicRuntimeAvailable: true,
    });
    expect(lowRamEnabledHtml).toContain('id="setting-unclassic"');
    expect(lowRamEnabledHtml).toContain("below the 128 MB minimum for UnClassic");
    expect(lowRamEnabledHtml).toContain('data-section="memory"');

    const ramQualified: VmProfile = {
      ...installed922,
      system_disk: "/tmp/sys.dsk",
      media_rom: { family: "v02.28" },
    } as VmProfile;
    const basePolicy = {
      architecture: {
        visible: true,
        effective: "coherent",
        choices: [],
        newclassicUnavailableReason: null,
        requires256MbForChange: false,
        snapshot: { visible: false, canRevert: false, canDelete: false, takenAt: null },
      },
    };
    const ramEnabledMemoryHtml = renderHardwarePage(ramQualified, false, "memory", {
      ...context,
      unclassicRuntimeAvailable: true,
      vmPolicies: {
        ...basePolicy,
        ram: {
          sizes: [64, 128, 256, 512, 768, 1024].map((mb) => ({
            mb,
            available: true,
            unavailableReason: null,
            requiresQualifiedConfig: mb !== 256,
            supportsVmOn: [128, 256, 512, 768].includes(mb),
          })),
          baseUnavailableReason: null,
          helpText: "256 MB is the default.",
          requires256MbForArchChange: false,
          guestVm: { choice: "auto", onAvailable: true, onUnavailableReason: null, helpText: "VM" },
        },
      },
    });
    expect(ramEnabledMemoryHtml).not.toMatch(/value="64"[^>]*disabled/);
    const unclassicOnMemoryHtml = renderHardwarePage(
      { ...ramQualified, unclassic: { enabled: true, token: "t", host_home: "/tmp" } } as VmProfile,
      false,
      "memory",
      {
        ...context,
        unclassicRuntimeAvailable: true,
        vmPolicies: {
          ...basePolicy,
          ram: {
            sizes: [64, 128, 256, 512, 768, 1024].map((mb) => ({
              mb,
              available: mb >= 128,
              unavailableReason: mb < 128 ? "64 MB is not enough memory for UnClassic." : null,
              requiresQualifiedConfig: mb !== 256,
              supportsVmOn: [128, 256, 512, 768].includes(mb),
            })),
            baseUnavailableReason: null,
            helpText: "UnClassic requires at least 128 MB (128, 256, 512, 768 or 1024 MB).",
            requires256MbForArchChange: false,
            guestVm: { choice: "auto", onAvailable: true, onUnavailableReason: null, helpText: "VM" },
          },
        },
      },
    );
    expect(unclassicOnMemoryHtml).toMatch(/value="64"[^>]*disabled/);
    expect(unclassicOnMemoryHtml).toContain("UnClassic requires at least 128 MB");
  });

  it("renders inline runtime install controls when missing and explains eligibility on ineligible Macs", () => {
    const installed922: VmProfile = {
      ...mac,
      storage_topology: "native-separate-v1",
      os_target: "macos922",
      newworld_boot_role: "installed",
    };
    const missing = renderHardwarePage(installed922, false, "unclassic", {
      ...context,
      unclassicRuntimeAvailable: false,
      unclassicView: {
        status: {
          available: false,
          managedInstalled: false,
          installerAvailable: true,
          version: "0.2.0",
          license: "GPL-2.0-or-later",
          licenseUrl: "https://www.gnu.org/licenses/old-licenses/gpl-2.0.html",
          sourceUrl: "https://github.com/khawkins98/SheepStation/releases/tag/unclassic-runtime-0.2.0",
          installerBytes: 751_904_205,
        },
        pending: null,
        error: null,
      },
    });
    expect(missing).not.toContain('id="setting-unclassic"');
    expect(missing).not.toContain("open-app-settings");
    expect(missing).toContain('data-action="unclassic" data-unclassic="install"');
    expect(missing).toContain("Install Linux Runtime");
    expect(hardwareSummary(installed922, "unclassic", (p) => p, false)).toBe("Not installed");

    for (const ineligible of [
      { ...mac, machine_target: "oldworld", storage_topology: undefined } as VmProfile,
      { ...installed922, os_target: "macos921" } as VmProfile,
      { ...installed922, system_architecture: "newclassic" } as VmProfile,
      mac,
    ]) {
      const html = renderHardwarePage(ineligible, false, "unclassic", {
        ...context,
        unclassicRuntimeAvailable: true,
      });
      expect(html).not.toContain('id="setting-unclassic"');
      expect(html).toContain("UnClassic requires an installed Mac OS 9.2.2 New World Mac");
      expect(hardwareSummary(ineligible, "unclassic", (p) => p, true)).toBe("Unavailable");
    }

    // Previously installed-then-disabled UnClassic must NOT bypass eligibility, RAM, or runtime checks.
    const disabledPreviously = { unclassic: { enabled: false, token: "t" } };
    const disabledIneligible: VmProfile = {
      ...installed922,
      system_architecture: "newclassic",
      ...disabledPreviously,
    } as VmProfile;
    expect(
      renderHardwarePage(disabledIneligible, false, "unclassic", {
        ...context,
        unclassicRuntimeAvailable: true,
      }),
    ).not.toContain('id="setting-unclassic"');
    expect(hardwareSummary(disabledIneligible, "unclassic", (p) => p, true)).toBe("Unavailable");

    const disabledMissingRuntime: VmProfile = {
      ...installed922,
      ...disabledPreviously,
    } as VmProfile;
    expect(
      renderHardwarePage(disabledMissingRuntime, false, "unclassic", {
        ...context,
        unclassicRuntimeAvailable: false,
      }),
    ).not.toContain('id="setting-unclassic"');
    expect(hardwareSummary(disabledMissingRuntime, "unclassic", (p) => p, false)).toBe("Not installed");

    const disabledLowRam: VmProfile = {
      ...installed922,
      ram_mb: 64,
      ...disabledPreviously,
    } as VmProfile;
    expect(
      renderHardwarePage(disabledLowRam, false, "unclassic", {
        ...context,
        unclassicRuntimeAvailable: true,
      }),
    ).not.toContain('id="setting-unclassic"');
    expect(hardwareSummary(disabledLowRam, "unclassic", (p) => p, true)).toBe("Needs 128 MB");

    // Enabled UnClassic with missing runtime or ineligible profile keeps toggle so user can turn it off,
    // and explains the broken precondition explicitly.
    const enabledMissingRuntime: VmProfile = {
      ...installed922,
      unclassic: { enabled: true, token: "t" },
    } as VmProfile;
    const enabledMissingHtml = renderHardwarePage(enabledMissingRuntime, false, "unclassic", {
      ...context,
      unclassicRuntimeAvailable: false,
    });
    expect(enabledMissingHtml).toMatch(/id="setting-unclassic"[^>]*checked/);
    expect(enabledMissingHtml).toContain("UnClassic Linux Runtime is not installed");

    // ATAPI slave slot contention: optical ISO or Exchange disk surfaces an explicit non-blocking notice.
    const withOptical: VmProfile = {
      ...enabledMissingRuntime,
      runtime_optical_media: "/tmp/GliderPRO.iso",
    };
    const opticalNoticeHtml = renderHardwarePage(withOptical, false, "unclassic", {
      ...context,
      discLabelFor: () => "Glider PRO",
      unclassicRuntimeAvailable: true,
    });
    expect(opticalNoticeHtml).toContain("data-unclassic-slot-notice");
    expect(opticalNoticeHtml).toContain("Glider PRO");
    expect(opticalNoticeHtml).toContain("start this Mac from SheepStation");
    expect(opticalNoticeHtml).toContain("Shortcuts copied onto your Mac startup disk still launch UnClassic normally");
    expect(hardwareSummary(withOptical, "unclassic", (p) => p, true)).toBe("On · Slot in use");

    const opticalPageHtml = renderHardwarePage(withOptical, false, "optical", {
      ...context,
      discLabelFor: () => "Glider PRO",
      unclassicRuntimeAvailable: true,
    });
    expect(opticalPageHtml).toContain("data-unclassic-slot-notice");
    expect(opticalPageHtml).toContain("start this Mac from SheepStation");

    const withExchange: VmProfile = {
      ...enabledMissingRuntime,
      exchange_disk: "/tmp/exchange.dsk",
    };
    const exchangeNoticeHtml = renderHardwarePage(withExchange, false, "unclassic", {
      ...context,
      unclassicRuntimeAvailable: true,
    });
    expect(exchangeNoticeHtml).toContain("data-unclassic-slot-notice");
    expect(exchangeNoticeHtml).toContain("removable disk currently occupies the second disk slot");
    expect(hardwareSummary(withExchange, "unclassic", (p) => p, true)).toBe("On · Slot in use");

    const runningUnclassicOptical = renderHardwarePage(enabledMissingRuntime, true, "optical", {
      ...context,
      unclassicRuntimeAvailable: true,
      unclassicDiskAttached: true,
    });
    expect(runningUnclassicOptical).toContain("In use by UnClassic volume");
    expect(runningUnclassicOptical).toContain("data-unclassic-slot-notice");
    expect(runningUnclassicOptical).toMatch(/data-action="insert-runtime-optical"[^>]*disabled/);
    expect(runningUnclassicOptical).toMatch(/data-action="show-catalog"[^>]*disabled/);
    expect(hardwareSummary(enabledMissingRuntime, "optical", (p) => p, true, true)).toBe("In use by UnClassic");
  });

});

describe("Guest Services", () => {
  const diskService = { token: "run", runtime: false, updates: false, depot: false, ready: true, mode: "info" as const, report: "/private/<report>" };
  it("offers Sheep Apps downloads only when configured and keeps the local picker", () => {
    const page = (changes: Partial<typeof diskService> & { private_updates?: boolean }) =>
      renderHardwarePage(mac, true, "guest-services", { ...context, diskService: { ...diskService, ...changes } });
    for (const action of ["guest-updates-download", "guest-updates-cached"]) {
      expect(page({})).not.toContain(action);
      expect(page({ private_updates: true })).toContain(action);
      expect(page({ private_updates: true, ready: false })).not.toContain(action);
      expect(page({ private_updates: true, updates: true })).not.toContain(action);
    }
    expect(page({})).toContain("Insert SheepStation Disc…");
    expect(page({ private_updates: true })).toContain("Download and Insert Sheep Apps");
    expect(page({ private_updates: true })).toContain("Insert SheepStation Disc…");
  });
  it("shows Sheep Apps in the catalog and only enables delivery for an eligible drive", () => {
    const channel = { ...diskService, private_updates: true };
    const download = "Download and Insert Sheep Apps";
    expect(renderSheepAppsEntry(channel, true, false)).toContain(download);
    expect(renderSheepAppsEntry(diskService, true, false)).toContain("Open Guest Services");
    const mounted = renderSheepAppsEntry({ ...channel, updates: true }, true, true);
    expect(mounted).toContain("copy the entire Sheep Updates folder");
    expect(mounted).not.toContain(download);
    expect(renderSheepAppsEntry(channel, true, true)).not.toContain(download);
    expect(renderSheepAppsEntry({ ...channel, unclassic_disk_attached: true }, true, false)).not.toContain(download);
    expect(renderSheepAppsEntry({ ...channel, ready: false }, true, false)).not.toContain(download);
    expect(renderSheepAppsEntry(null, false, false)).toContain("Start this Mac");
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


it.each(["checking", "incomplete"] as const)("shows optical ownership for installed %s after relaunch", (os93_setup) => {
  const vm: VmProfile = { ...mac, storage_topology: "native-separate-v1", newworld_boot_role: "installed", os93_setup, runtime_optical_media: "/saved.iso", installer_media: "/apple.cdr" };
  const html = renderHardwarePage(vm, true, "optical", context);
  if (os93_setup === "checking") {
    expect(html).toContain("If the Apple CD stays on the desktop, eject it in Finder.");
    expect(html).not.toContain("saved.iso");
    expect(html).toMatch(/data-action="eject-runtime-optical"[^>]*disabled/);
    expect(hardwareSummary(vm, "optical")).toBe("Setup discs eject automatically");
  } else {
    expect(html).toContain("saved.iso");
    expect(html).not.toContain("setup CD");
    expect(html).not.toMatch(/data-action="eject-runtime-optical"[^>]*disabled/);
    expect(hardwareSummary(vm, "optical")).toBe("saved.iso");
  }
});

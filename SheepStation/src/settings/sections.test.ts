import { beforeAll, describe, expect, it, vi } from "vitest";
import type { VmProfile } from "../shared/ipc-types.ts";
import { getPref, getPrefs } from "./prefs-cache.ts";
import { renderSettingsSectionContent, sheepSslChoice, sheepSslSimplifyChoice, vdeHostStatusText, type SettingsRenderContext } from "./sections.ts";
import { settingsHelpContent } from "./context-help.ts";
import type { WritableVolumesStatus } from "../shared/writable-volumes.ts";

vi.mock("./prefs-cache.ts", async (importOriginal) => {
  const actual = await importOriginal<typeof import("./prefs-cache.ts")>();
  return { ...actual, getPref: vi.fn(actual.getPref), getPrefs: vi.fn(actual.getPrefs) };
});

const context: SettingsRenderContext = {
  developerTools: false,
  mediaCheck: null,
  backups: new Map(),
  debugEnvVars: () => ({}),
  discLabelFor: (path) => path,
  writableVolumes: null,
};

beforeAll(() => {
  // The renderer is pure but its shared HTML escaper normally delegates to a browser text node.
  // Supply that one DOM contract rather than switching the whole unit suite to a heavyweight DOM.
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

const mediaRom: NonNullable<VmProfile["media_rom"]> = {
  family: "v02.28", path: "/cache/rom", asset: "rom-newworld-922", sha256: "", md5: "",
  source_path: "/media/startup", source_size: 1, source_mtime_ns: 1,
  filesystem: "hfs", catalog_path: "System Folder:Mac OS ROM",
};

function profile(startupSoundName?: string): VmProfile {
  return {
    id: "test.sheepvm",
    name: "Test Mac",
    rom_path: "",
    ram_mb: 256,
    disk_paths: [],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    ati_graphics: false,
    startup_sound: startupSoundName ? "startup-sound-deadbeef.wav" : null,
    startup_sound_name: startupSoundName ?? null,
  };
}

describe("Hosted OpenGL Preview", () => {
  it("explains the startup partition requirement before directing a Mac with a custom ROM to Guest Tools", () => {
    const mac: VmProfile = {
      ...profile(),
      storage_topology: "native-separate-v1",
      newworld_boot_role: "installed",
      rom_override: "/media/Mac OS ROM",
    };
    const html = renderSettingsSectionContent(mac, false, "display", context);
    expect(html).toContain('id="setting-hosted-opengl" disabled aria-describedby="hosted-opengl-rom-requirement"');
    expect(html).toContain("Use Boot Media ROM");
    expect(html).toContain("one bootable Mac OS 9.2.2 partition");
    expect(html).toContain("run Restore Apple OpenGL");
    expect(html).not.toContain("Run Install Hosted OpenGL");
  });

  it("offers the preview on installed Standard Display and SheepStation Display Macs and locks it while running", () => {
    const mac = { ...profile(), installed_partition: 6, active_boot_partition: 6 };
    const sheepstationMac: VmProfile = {
      ...mac,
      graphics_adapter: "sheepstation",
    };
    const settings = (vm: VmProfile, running = false, devTools = false) =>
      renderSettingsSectionContent(vm, running, "display", { ...context, developerTools: devTools });

    expect(settings(profile())).not.toContain('id="setting-hosted-opengl"');
    expect(settings({ ...mac, ati_graphics: true })).not.toContain('id="setting-hosted-opengl"');
    expect(settings({ ...mac, r100_graphics: true })).not.toContain('id="setting-hosted-opengl"');
    expect(settings({ ...sheepstationMac, system_architecture: "newclassic" })).not.toContain('id="setting-hosted-opengl"');
    expect(settings(mac)).toContain('id="setting-hosted-opengl"');
    expect(settings(mac)).toContain('<option value="false" selected>Off</option>');
    expect(settings(sheepstationMac)).toContain('id="setting-hosted-opengl"');
    expect(settings(sheepstationMac, false, true)).toContain('id="setting-hosted-opengl"');
    expect(settings(sheepstationMac)).toContain('<option value="false" selected>Off</option>');
    expect(settings(sheepstationMac)).toContain("SheepRazor 0.2.2");
    expect(settings(sheepstationMac)).toContain("Isaac Braud");
    expect(settings({ ...mac, hosted_opengl: true }, true))
      .toContain('id="setting-hosted-opengl" disabled');
    expect(settings({ ...sheepstationMac, hosted_opengl: true }, true))
      .toContain('id="setting-hosted-opengl" disabled');
    expect(settings({ ...mac, hosted_opengl: true }))
      .toContain('id="setting-graphics-adapter" disabled');
    expect(settings({ ...sheepstationMac, hosted_opengl: true }))
      .toContain('id="setting-graphics-adapter" disabled');
  });
});

describe("Audio settings", () => {
  it("labels startup playback honestly and renders an unchanged existing Mac", () => {
    const html = renderSettingsSectionContent(profile(), false, "sound", context);
    expect(html).toContain("Host-timed, not hardware-emulated.");
    expect(html).toContain("New Macs start with SheepStation's original bundled chime");
    expect(html).toContain("existing Macs keep their prior choice");
    expect(html).toContain("No Apple recording is included.");
    expect(html).toContain('data-action="browse-startup-chimes"');
    expect(html).toContain('data-action="watch-startup-chime-history"');
    expect(html).toContain('data-action="read-startup-chime-history"');
    expect(html).toContain('data-action="use-default-startup-sound"');
    expect(html).toContain('data-action="clear-startup-sound"');
    expect(html).toContain("Only use recordings you have the right to use");
    expect(html).toContain("Choose File…");
    expect(html).toContain("No Startup Chime");
  });

  it("escapes the selected display name and keeps all three choices reversible", () => {
    const html = renderSettingsSectionContent(profile('<bong & "boom">.aiff'), false, "sound", context);
    expect(html).toContain("&lt;bong &amp; &quot;boom&quot;&gt;.aiff");
    expect(html).not.toContain('<bong & "boom">.aiff');
    expect(html).toContain('data-action="clear-startup-sound"');
    expect(html).toContain('data-action="use-default-startup-sound"');
    expect(html).toContain('data-action="choose-startup-sound"');
  });

  it("locks the selector while the Mac is running", () => {
    const html = renderSettingsSectionContent(profile("bong.wav"), true, "sound", context);
    expect(html).toContain('disabled aria-describedby="sound-lock-note"');
    expect(html).toContain("Shut down this Mac to change its sound configuration.");
  });
});

describe("Guest Virtual Memory diagnostics", () => {
  it("states what each of the three choices forwards at the next launch (#3451)", () => {
    // #2503: the manifest owns the setting; Diagnostics reports the next launch.
    const on = renderSettingsSectionContent({ ...profile(), guest_virtual_memory: true }, false, "debug", context);
    expect(on).not.toContain('id="debug-guest-vm"');
    expect(on).toContain("On: NS_M18_GUEST_VM_OFF=0");
    expect(on).toContain("Mac Memory → Virtual Memory");
    expect(on).toContain("No choice here turns Virtual Memory on inside Mac OS");
    const off = renderSettingsSectionContent({ ...profile(), guest_virtual_memory: false }, false, "debug", context);
    expect(off).toContain("Off: NS_M18_GUEST_VM_OFF=1");
    const follow = renderSettingsSectionContent(profile(), false, "debug", context);
    expect(follow).toContain("Follow Mac OS (default): no launch variable");
    for (const html of [on, off, follow]) {
      const block = html.slice(html.indexOf("Guest Virtual Memory"), html.indexOf("debug-NS_JIT_VERIFY"));
      expect(block).not.toMatch(/experimental|not stable for normal use|do not expect a usable desktop/i);
    }
  });

  it("distinguishes a forwarded request from observed VM-shadow publication", () => {
    const requested = renderSettingsSectionContent(profile(), true, "debug", {
      ...context,
      guestVmRuntimeStatus: { runId: 1, requested: true, observed: false },
    });
    expect(requested).toContain("Not yet observed.");
    expect(requested).toContain("not evidence that Virtual Memory is off");

    // #3451: Follow Mac OS forwards nothing, but a guest-controlled default may still start VM.
    const followDefault = renderSettingsSectionContent(profile(), true, "debug", {
      ...context,
      guestVmRuntimeStatus: { runId: 1, requested: false, observed: false, vmState: "guest-controlled" },
    });
    expect(followDefault).toContain("Not yet observed.");
    expect(followDefault).not.toContain("Not requested");
    const declined = renderSettingsSectionContent(profile(), true, "debug", {
      ...context,
      guestVmRuntimeStatus: { runId: 1, requested: false, observed: false, vmState: "hybrid" },
    });
    expect(declined).toContain("stays off for this run");
    expect(declined).not.toContain("Not yet observed.");

    const observed = renderSettingsSectionContent(profile(), true, "debug", {
      ...context,
      guestVmRuntimeStatus: {
        runId: 1,
        requested: true,
        observed: true,
        observation: "[XLATE] VM-SHADOW DECLINED",
      },
    });
    expect(observed).toContain("Virtual Memory shadow publication observed.");
    expect(observed).toContain("does not establish that Virtual Memory activation completed");

    const policyFollow = renderSettingsSectionContent(profile(), true, "debug", {
      ...context,
      guestVmRuntimeStatus: { runId: 1, requested: false, observed: false, vmPolicy: "guest-controlled" },
    });
    expect(policyFollow).toContain("Startup policy: this Mac's own Virtual Memory setting decides");
    expect(policyFollow).toContain("Not yet observed.");
    expect(policyFollow).not.toContain("No Virtual Memory receipt yet");

    const policyHybrid = renderSettingsSectionContent(profile(), true, "debug", {
      ...context,
      guestVmRuntimeStatus: { runId: 1, requested: false, observed: false, vmPolicy: "hybrid" },
    });
    expect(policyHybrid).toContain("Startup policy: Virtual Memory stays off");
    expect(policyHybrid).not.toContain("No Virtual Memory receipt yet");
  });

  it("renders NS_JIT_PROFILE and the NS_USE_JIT=0 Virtual Memory Off warning in Diagnostics", () => {
    const off = renderSettingsSectionContent(profile(), false, "debug", context);
    expect(off).toContain('id="debug-NS_JIT_PROFILE"');
    expect(off).toContain('<option value="" selected>Off</option>');
    expect(off).toContain('<option value="1" >On — count per-block executions (NS_JIT_PROFILE=1)</option>');
    expect(off).toContain("Follow Mac OS Virtual Memory default");
    expect(off).not.toContain("#3451");
    expect(off).toContain("[GUEST-IJIT] FATAL");
    expect(off).toContain("Mac Memory → Virtual Memory");
    expect(off).toContain("Off");

    const on = renderSettingsSectionContent(profile(), false, "debug", {
      ...context,
      debugEnvVars: () => ({ NS_JIT_PROFILE: "1", NS_USE_JIT: "0" }),
    });
    expect(on).toContain('<option value="1" selected>On — count per-block executions (NS_JIT_PROFILE=1)</option>');
    expect(on).toContain('<option value="0" selected>Force interpreter (NS_USE_JIT=0)</option>');
  });

  it("wires NS_INPUT_LOCKOUT as a live RPC toggle without legacy file-polling copy", () => {
    const html = renderSettingsSectionContent(profile(), false, "debug", context);
    expect(html).toContain('id="debug-NS_INPUT_LOCKOUT"');
    expect(html).toContain('data-action="runtime-toggle"');
    expect(html).toContain('data-rkey="input_lockout"');
    expect(html).not.toContain("within ~5 seconds");
    expect(html).toContain("changes apply immediately while this Mac is running, or on the next start.");
  });
});

describe("Removable ATA disk settings", () => {
  function installedProfile(): VmProfile {
    return {
      ...profile(),
      storage_topology: "native-separate-v1",
      system_disk: "/managed/system.dsk",
      newworld_boot_role: "installed",
    };
  }

  it("offers a managed import without claiming unsupported hardware", () => {
    const html = renderSettingsSectionContent(installedProfile(), false, "storage", context);
    expect(html).toContain("Removable Disk");
    expect(html).toContain('data-action="import-removable-disk"');
    // #2531: the plain label leads; the mechanism is still reachable, through contextual help.
    expect(mechanismDetails(html)).toContain("writable ATA/APM HFS images");
    expect(outsideFolds(html)).not.toMatch(/\bATA\b|\bAPM\b|\bHFS\b/);
    // The fact, not the phrasing: an imported image becomes a verified copy this Mac owns.
    expect(html).toContain("verified copy owned by this Mac");
    expect(mechanismDetails(html)).toContain("USB storage, Zip hardware identity, and external floppy transport are not yet implemented");
    expect(html).toContain('data-help="future-hardware"');
    expect(html).toContain("Planned");
    expect(html).not.toContain("Attach Floppy Image");
    expect(html).not.toContain("Attach Zip Disk");
    expect(html).not.toContain("Attach USB Storage");
  });

  it("distinguishes an imported image and disables Exchange-only transfer", () => {
    const vm = installedProfile();
    vm.exchange_disk = "/managed/removable.dsk";
    vm.exchange_disk_kind = "imported-image";
    const html = renderSettingsSectionContent(vm, false, "storage", context);
    // The distinguishing FACT, not one phrasing of it: this image was imported and the copy
    // belongs to this Mac. Pinning the exact sentence made the vocabulary sweep fail on a
    // change that altered nothing real.
    expect(html).toContain("Imported image");
    expect(html).toMatch(/owned by this Mac|this Mac&#39;s copy/);
    expect(html).toContain('data-action="import-exchange-file" data-id="test.sheepvm" disabled');
    expect(html).toContain('data-action="export-exchange-file" data-id="test.sheepvm" disabled');
  });

  it("offers reconnect for a retained imported image", () => {
    const vm = installedProfile();
    vm.exchange_disk_kind = "imported-image";
    const html = renderSettingsSectionContent(vm, false, "storage", context);
    expect(html).toContain('data-action="reconnect-removable-disk"');
    expect(html).toContain('data-action="import-removable-disk" data-id="test.sheepvm" disabled');
  });
});

describe("Optical Drive settings", () => {
  function installedProfile(): VmProfile {
    return {
      ...profile(),
      storage_topology: "native-separate-v1",
      system_disk: "/managed/system.dsk",
      newworld_boot_role: "installed",
    };
  }

  it("shows the disc's title, not its raw cache path", () => {
    const vm = installedProfile();
    vm.runtime_optical_media =
      "/Users/x/Library/Application Support/SheepStation/staged/deadbeef.img";
    const titled: SettingsRenderContext = {
      ...context,
      discLabelFor: (path) => (path === vm.runtime_optical_media ? "Glider PRO" : path),
    };
    const html = renderSettingsSectionContent(vm, false, "storage", titled);
    expect(html).toContain("Glider PRO");
    expect(html).not.toContain("deadbeef.img");
  });

  it("shows 'No disc' when nothing is inserted, without calling the lookup", () => {
    const vm = installedProfile();
    const discLabelFor = vi.fn((path: string) => path);
    const html = renderSettingsSectionContent(vm, false, "storage", { ...context, discLabelFor });
    expect(html).toContain("No disc");
    expect(discLabelFor).not.toHaveBeenCalled();
  });

  it("includes Guest Tools in CD/DVD settings and hides the SheepSSL off-note when applicable", () => {
    const vm = installedProfile();
    const baseStatus = {
      available: true,
      unavailableReason: null,
      volumeName: "SheepStation Guest Tools",
      discVersion: 1,
      updateAvailable: false,
      seenDiscVersion: null,
      updatedComponents: [],
      holdingOlderDisc: false,
      components: [{
        id: "secure-web-certificate",
        name: "Secure Web Certificate",
        version: 1,
        description: "Installs the certificate.",
        folder: "Secure Web Certificate",
        instructions: 'Open the folder and double-click "Install Certificate".',
        guideUrl: "http://10.0.2.2:4430/",
        applies: true,
        note: "SheepSSL is off for this Mac.",
      }],
    };
    const applicable = renderSettingsSectionContent(vm, true, "storage", {
      ...context,
      guestTools: baseStatus,
    });
    expect(applicable).toContain('id="guest-tools-group"');
    expect(applicable).toContain('"SheepStation Setup"');
    expect(applicable).toContain("type “sheep” in the disc window and press Command-O");
    expect(applicable).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    expect(applicable).not.toContain("SheepSSL is off for this Mac.");

    const off = renderSettingsSectionContent(vm, true, "storage", {
      ...context,
      guestTools: { ...baseStatus, components: [{ ...baseStatus.components[0], applies: false }] },
    });
    expect(off).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    expect(off).toContain("SheepSSL is off for this Mac.");
    expect(applicable).not.toContain('id="guest-tools-update"');

    const olderDiscWithoutUpdate = renderSettingsSectionContent(vm, true, "storage", {
      ...context,
      guestTools: { ...baseStatus, updateAvailable: false, holdingOlderDisc: true },
    });
    expect(olderDiscWithoutUpdate).not.toContain('id="guest-tools-update"');
    expect(olderDiscWithoutUpdate).not.toContain("older Guest Tools disc");

    const updated = renderSettingsSectionContent(vm, true, "storage", {
      ...context,
      guestTools: {
        ...baseStatus,
        discVersion: 2,
        updateAvailable: true,
        seenDiscVersion: 1,
        updatedComponents: ["secure-web-certificate"],
        holdingOlderDisc: false,
      },
    });
    expect(updated).toContain('id="guest-tools-update"');
    expect(updated).toContain("Update available:");
    expect(updated).toContain("Secure Web Certificate");
  });

  it("includes Software Library in Optical Drive settings and disables it when a removable disk holds the drive", () => {
    const usable = renderSettingsSectionContent(installedProfile(), true, "storage", context);
    expect(usable).toContain('id="software-library-group"');
    expect(usable).toContain('data-action="show-catalog"');
    expect(usable).not.toContain('data-action="show-classic-software"');
    expect(usable).not.toMatch(/data-action="show-catalog"[^>]*disabled/);
    expect(usable).toContain("Software Library…");

    const blocked = renderSettingsSectionContent(
      { ...installedProfile(), exchange_disk: "/managed/exchange.dsk" },
      false,
      "storage",
      context,
    );
    expect(blocked).toMatch(/data-action="show-catalog"[^>]*disabled/);
  });
});

describe("Rage128Ps host renderer settings", () => {
  it("offers capability-detected Metal with a durable CPU fallback", () => {
    const vm = profile();
    vm.ati_graphics = true;
    const html = renderSettingsSectionContent(vm, false, "display", context);
    expect(html).toContain("Host 3D Renderer");
    expect(html).toContain("Automatic — Metal with CPU fallback");
    expect(html).toContain("CPU only — compatibility");
    expect(html).toContain('value="auto" selected');
    expect(mechanismDetails(html)).toContain("Linux and hosts without Metal remain on CPU");
    expect(mechanismDetails(html)).toContain("37.5% higher presentation cadence");
    expect(mechanismDetails(html)).toContain("not a general game-FPS claim");
  });

  it("renders the persisted CPU override and locks it while running", () => {
    const vm = profile();
    vm.ati_graphics = true;
    vm.host_3d_backend = "cpu";
    const html = renderSettingsSectionContent(vm, true, "display", context);
    expect(html).toContain('value="cpu" selected');
    expect(html).toContain('id="setting-host-3d-backend" disabled');
  });

  it("does not offer a host renderer for the compatibility framebuffer", () => {
    const html = renderSettingsSectionContent(profile(), false, "display", context);
    expect(html).not.toContain("Host 3D Renderer");
  });
});

describe("Work Disk and writable titles in Disks & CDs", () => {
  function installedVm(): VmProfile {
    return {
      id: "vm-1",
      name: "Test Mac",
      rom_path: "/rom",
      ram_mb: 256,
      disk_paths: [],
      cd_path: "",
      screen: "win/800/600",
      machine_target: "newworld",
      ati_graphics: false,
      storage_topology: "native-separate-v1",
      system_disk: "/managed/system.dsk",
      newworld_boot_role: "installed",
    } as VmProfile;
  }

  function status(overrides: Partial<WritableVolumesStatus> = {}): WritableVolumesStatus {
    return {
      supported: true,
      reason: null,
      running: true,
      measured: true,
      driverOpen: true,
      refnum: -95,
      windowRefusals: 0,
      armedAtLaunch: true,
      hasWorkDisk: true,
      workDiskDefaultMb: 250,
      workDiskMinMb: 32,
      workDiskMaxMb: 2000,
      volumes: [
        {
          path: "/vm/volumes/work.dsk",
          kind: "work-disk",
          label: "Work Disk",
          readOnly: false,
          attachAtStart: true,
          handedOver: false,
          handoverDir: null,
          bytes: 250 * 1024 * 1024,
          present: true,
          mountState: "mounted",
          hostWindow: false,
          drive: 3,
          volumeName: "Work Disk",
        },
      ],
      ...overrides,
    };
  }

  it("puts the Work Disk beside the system disk with its state and host access", () => {
    const html = renderSettingsSectionContent(installedVm(), true, "storage", {
      ...context,
      writableVolumes: status(),
    });
    expect(html).toContain("Work Disk &amp; Software Disks");
    expect(html).toContain("250 MB \u00b7 work disk \u00b7 on the Mac \u00b7 drop files here any time");
    expect(html).toContain('data-action="drop-files-on-volume"');
    expect(html).toContain('data-action="hand-over-volume"');
    // One Work Disk per Mac: the create control is spent.
    expect(html).toContain('data-action="create-work-disk" data-id="vm-1" disabled');
    // Local writable disk image picker stays enabled whenever writable volumes are supported.
    expect(html).toContain('data-action="attach-writable-disk-image" data-id="vm-1"');
    expect(html).not.toContain('data-action="attach-writable-disk-image" data-id="vm-1" disabled');
  });

  it("offers Put Back, and nothing else, while a disk is handed over", () => {
    const handed = status({
      volumes: [
        { ...status().volumes[0], handedOver: true, handoverDir: "/vm/handover/work", present: false },
      ],
    });
    const html = renderSettingsSectionContent(installedVm(), true, "storage", {
      ...context,
      writableVolumes: handed,
    });
    expect(html).toContain("on this computer");
    expect(html).toContain('data-action="put-volume-back"');
    expect(html).not.toContain('data-action="hand-over-volume"');
    // Removing a disk the user is still editing here would strand its files.
    expect(html).toContain(
      'data-action="forget-writable-volume" data-id="vm-1" data-volume="/vm/volumes/work.dsk" disabled',
    );
  });

  it("names the row as a drop target so a dragged file lands on the right disk", () => {
    const html = renderSettingsSectionContent(installedVm(), true, "storage", {
      ...context,
      writableVolumes: status(),
    });
    expect(html).toContain('data-volume-row="/vm/volumes/work.dsk"');
  });

  it("explains itself with the backend's own reason when the Mac cannot have one", () => {
    const html = renderSettingsSectionContent(installedVm(), false, "storage", {
      ...context,
      writableVolumes: status({
        supported: false,
        reason: "Finish installing Mac OS on this Mac before adding a Work Disk.",
        hasWorkDisk: false,
        volumes: [],
      }),
    });
    expect(html).toContain("Finish installing Mac OS on this Mac before adding a Work Disk.");
    expect(html).toContain("No writable disks yet.");
  });

  it("says in advance that a busy Mac is an ordinary answer", () => {
    const html = renderSettingsSectionContent(installedVm(), true, "storage", {
      ...context,
      writableVolumes: status(),
    });
    expect(html).toContain("close the file on the Mac and try again");
  });
});

describe("a Mac started before its disks existed", () => {
  it("says a restart is what it needs, rather than showing a disk that never arrives", () => {
    const status: WritableVolumesStatus = {
      supported: true,
      reason: null,
      running: true,
      measured: true,
      driverOpen: false,
      refnum: 0,
      windowRefusals: 0,
      armedAtLaunch: false,
      hasWorkDisk: true,
      workDiskDefaultMb: 250,
      workDiskMinMb: 32,
      workDiskMaxMb: 2000,
      volumes: [
        {
          path: "/vm/volumes/work.dsk",
          kind: "work-disk",
          label: "Work Disk",
          readOnly: false,
          attachAtStart: true,
          handedOver: false,
          handoverDir: null,
          bytes: 250 * 1024 * 1024,
          present: false,
          mountState: "not-mounted",
          hostWindow: false,
          drive: 0,
          volumeName: "Work Disk",
        },
      ],
    };
    const vm = {
      id: "vm-1",
      name: "Test Mac",
      rom_path: "/rom",
      ram_mb: 256,
      disk_paths: [],
      cd_path: "",
      screen: "win/800/600",
      machine_target: "newworld",
      ati_graphics: false,
      storage_topology: "native-separate-v1",
      system_disk: "/managed/system.dsk",
      newworld_boot_role: "installed",
    } as VmProfile;
    const html = renderSettingsSectionContent(vm, true, "storage", {
      ...context,
      writableVolumes: status,
    });
    expect(html).toContain("Shut this Mac down, then start it up again to use these disks.");
    // Starting again cannot help a Mac that cannot take disks at all.
    const refused = renderSettingsSectionContent(vm, true, "storage", {
      ...context,
      writableVolumes: { ...status, supported: false, reason: "New Classic cannot use Work Disks." },
    });
    expect(refused).not.toContain("start it up again");
    expect(refused).toContain("New Classic cannot use Work Disks.");
  });
});

/** Details stay reachable through either a control-bearing fold or contextual help. */
function mechanismDetails(html: string): string {
  const controls = [...html.matchAll(/<details[^>]*>([\s\S]*?)<\/details>/g)].map((match) => match[1]);
  const help = [...html.matchAll(/data-help="([^"]+)"/g)].map((match) => settingsHelpContent(match[1])?.body || "");
  return [...controls, ...help].join("\n");
}

/** What a newcomer reads before opening any fold. */
function outsideFolds(html: string): string {
  return html.replace(/<details[^>]*>[\s\S]*?<\/details>/g, "");
}

/**
 * #2531: a default Mac OS 9.2.2 Mac shows plain consequences first, and every mechanism the
 * screens used to lead with is still reachable as detail. These pin both halves.
 */
describe("Plain-language Configure for a 9.2.2 Mac", () => {
  it("Disks & CDs leads with what happens, not the media mechanism", () => {
    const html = renderSettingsSectionContent(profile(), false, "storage", context);
    const visible = outsideFolds(html);
    expect(visible).toContain("Choose a Mac OS disc for this Mac to start from.");
    expect(visible).toContain("What Happens to Changes");
    expect(visible).toContain('data-action="pick-newworld-media"');
    for (const jargon of [/\bHFS\b/, /\bAPM\b/, /Protected source/i, /Attachment Model/, /source media is protected/]) {
      expect(visible).not.toMatch(jargon);
    }
    const detail = mechanismDetails(html);
    expect(detail).toContain("bootable HFS or Apple Partition Map (APM) disk images, and ISO CD images");
    expect(detail).toContain("changes made inside Mac OS do not return to this source");
  });

  it("Disks & CDs still states the per-start validation once a source is chosen", () => {
    const html = renderSettingsSectionContent({ ...profile(), disk_paths: ["/media/922.iso"] }, false, "storage", context);
    expect(outsideFolds(html)).toContain("This Mac starts from a read-only copy of this disc.");
    expect(mechanismDetails(html)).toContain("Each start validates this source and builds source-preserving runtime media.");
  });

  it("Display explains where Rage 128 screen sizes are chosen and folds the inert controls away", () => {
    const html = renderSettingsSectionContent({ ...profile(), ati_graphics: true }, false, "display", context);
    const visible = outsideFolds(html);
    expect(visible).toContain("Control Panels → Monitors");
    expect(visible).not.toContain("Startup Resolution");
    expect(visible).not.toContain('id="setting-screen-preset"');
    // Still rendered (so switching back restores the stored value), still disabled.
    const folded = mechanismDetails(html);
    expect(folded).toContain("Startup Resolution");
    expect(html).toMatch(/id="setting-screen-preset"[^>]*disabled/);
    expect(html).toMatch(/id="setting-video_mode_list"[^>]*disabled/);
    expect(html).not.toMatch(/id="setting-dynamic_resize"[^>]*disabled/);
    // Follow belongs to Ps itself, so it must be visible before the collapsed Default controls.
    expect(html.indexOf('id="setting-dynamic_resize"')).toBeLessThan(html.indexOf('display-sizing-fold'));
  });

  it("Display keeps Startup Resolution in the open, enabled, for Standard Display", () => {
    const html = renderSettingsSectionContent(profile(), false, "display", context);
    expect(outsideFolds(html)).toContain("Startup Resolution");
    expect(html).not.toMatch(/id="setting-screen-preset"[^>]*disabled/);
    expect(html).not.toContain("Standard Display options");
  });
});

describe("Network settings on a Mac OS 9.2.2 Mac", () => {
  // #2670 B4 / #2790: AppleTalk starts on Ethernet at startup on Mac OS 9.2.2; NAT still cannot carry it between Macs.
  it("describes the Ethernet card and its limits, and keeps the backend choices", () => {
    const html = renderSettingsSectionContent({ ...profile(), media_rom: mediaRom, storage_topology: "native-separate-v1" }, false, "network", context);
    expect(html).not.toContain("not available for Mac OS 9.2.2");
    expect(html).not.toContain("freezes the Mac");
    expect(html).not.toContain("does not start on Ethernet");
    expect(html).toContain('id="setting-ethernet-adapter"');
    expect(html).toContain('<option value="gmac" selected>');
    expect(html).toContain('<option value="host-call"');
    expect(html).toContain("AppleTalk starts on Ethernet at startup");
    expect(html).toContain("cannot be reached from outside");
    expect(html).not.toContain("#2670");
    expect(html).not.toContain("#2790");
    expect(html).not.toContain('id="setting-vncserver"');
    expect(html).toContain('id="setting-ether"');
    expect(html).toContain('<option value="vde"');
    expect(html).toContain('<option value="slirp"');
  });

  it("keeps GMAC recovery available when a saved adapter outlives its configuration", () => {
    const vm = { ...profile(), storage_topology: "native-separate-v1", media_rom: { ...mediaRom, family: "v02.27" } };
    expect(renderSettingsSectionContent(vm, false, "network", context)).not.toContain("setting-ethernet-adapter");
    const prefs = vi.mocked(getPref);
    const previous = prefs.getMockImplementation();
    prefs.mockImplementation(key => key === "ethernet_adapter" ? "host-call" : "");
    try {
      const html = renderSettingsSectionContent(vm, false, "network", context);
      expect(html).toContain('<option value="host-call" disabled selected>');
      expect(html).toContain('<option value="gmac" >');
    } finally {
      if (previous) prefs.mockImplementation(previous);
      else prefs.mockReset();
    }
  });

  it.each([
    ["vde", "/tmp/vde.ctl", true],
    ["vde:/tmp/<local switch>", "/tmp/&lt;local switch&gt;", false],
    ["vde:cmd://private", "custom VDE endpoint", false],
  ])("shows setup for the selected VDE endpoint %s", (ether, endpoint, defaultCommand) => {
    vi.mocked(getPref).withImplementation(key => key === "ether" ? ether : "", () => {
      const html = renderSettingsSectionContent(profile(), false, "network", context);
      expect(html).toContain('<option value="vde" selected>');
      expect(html).toContain(endpoint);
      expect(html).not.toContain("cmd://private");
      expect(html.includes("vde_switch -s /tmp/vde.ctl --nostdin")).toBe(defaultCommand);
    });
  });

  it.each(["slirp", ""])("omits VDE setup for connection %j", (ether) => {
    vi.mocked(getPref).withImplementation(key => key === "ether" ? ether : "", () => {
      expect(renderSettingsSectionContent(profile(), false, "network", context)).not.toContain('id="vde-setup"');
    });
  });

  it("defers endpoint guidance for duplicate saved networking entries", () => {
    const entries = ["vde:/tmp/first-switch", "vde:/tmp/last-switch"];
    vi.mocked(getPref).withImplementation(key => key === "ether" ? entries[0] : "", () => {
      vi.mocked(getPrefs).withImplementation(key => key === "ether" ? entries : [], () => {
        const html = renderSettingsSectionContent(profile(), false, "network", context);
        expect(html).toContain("multiple saved networking entries");
        expect(html).not.toContain("vde-host-status");
        expect(html).not.toContain("/tmp/first-switch");
        expect(html).not.toContain("/tmp/last-switch");
      });
    });
  });

  it("distinguishes finding a socket file from finding a local helper", () => {
    expect(vdeHostStatusText({ socketFound: true, helperFound: false }, true))
      .toBe("Socket file found. SheepStation checks the connection at startup.");
    expect(vdeHostStatusText({ socketFound: false, helperFound: true }, true))
      .toContain("No socket file found at the configured path. The vde_switch command was found");
    expect(vdeHostStatusText({ socketFound: false, helperFound: false }, false))
      .toContain("The vde_switch command was not found. To run your own switch, one option is brew install vde.");
  });

  describe("SheepSSL secure web (#3725, #3757)", () => {
    const vm = () => ({ ...profile(), media_rom: mediaRom, storage_topology: "native-separate-v1" });
    const withPrefs = (prefs: Record<string, string>, run: () => void) => {
      const mocked = vi.mocked(getPref);
      const previous = mocked.getMockImplementation();
      mocked.mockImplementation(key => prefs[key] ?? "");
      try { run(); } finally {
        if (previous) mocked.mockImplementation(previous);
        else mocked.mockReset();
      }
    };
    const select = (html: string) => html.match(/<select class="input" id="setting-sheepssl"[^>]*>/)?.[0] ?? "";
    const built = { ...context, sheepsslEngine: true };

    it("reads the stored choice, with no key as Automatic", () => {
      expect(sheepSslChoice("")).toBe("auto");
      expect(sheepSslChoice(undefined)).toBe("auto");
      expect(sheepSslChoice("auto")).toBe("auto");
      expect(sheepSslChoice("false")).toBe("auto"); // pre-#3757 backfill: never touched
      expect(sheepSslChoice("on")).toBe("on");
      expect(sheepSslChoice("true")).toBe("on");
      expect(sheepSslChoice("off")).toBe("off");
      // Hand-edited spellings read as the engine resolves them (#47 review); only the exact
      // pre-#3757 `false` backfill is Automatic, because the backend migration removes it.
      for (const on of ["1", "yes", "YES", "On", "TRUE"]) expect(sheepSslChoice(on), on).toBe("on");
      for (const off of ["0", "no", "No", "OFF", "FALSE"]) expect(sheepSslChoice(off), off).toBe("off");
      for (const auto of ["Auto", "bogus", null]) expect(sheepSslChoice(auto), String(auto)).toBe("auto");
      // The simplifier pref has no migration: `false` is Off, like the engine.
      expect(sheepSslSimplifyChoice("false")).toBe("off");
      for (const on of ["1", "yes", "true", "on", "ON"]) expect(sheepSslSimplifyChoice(on), on).toBe("on");
      for (const off of ["0", "no", "off", "Off"]) expect(sheepSslSimplifyChoice(off), off).toBe("off");
      for (const auto of ["", undefined, "auto", "simplified"]) {
        expect(sheepSslSimplifyChoice(auto), String(auto)).toBe("auto");
      }
    });

    it("defaults to Automatic and says what Automatic does now", () => {
      withPrefs({ ether: "slirp" }, () => {
        const off = renderSettingsSectionContent(vm(), false, "network", built);
        expect(off).toContain("SheepSSL secure web (experimental)");
        expect(select(off)).not.toContain("disabled");
        expect(off).toContain('<option value="auto" selected>Automatic (default)</option>');
        expect(off).toContain('<option value="on" >On</option>');
        expect(off).toContain('<option value="off" >Off</option>');
        expect(off).not.toContain('id="sheepssl-reason"');
        expect(off).toContain("Automatic: currently off.");
        expect(off).toContain("macOS checks each site’s certificate");
        expect(off).toContain("Insert SheepStation Disc");
        expect(off).toContain('"SheepStation Setup"');
        expect(off).toContain("<code>http://10.0.2.2:4430/</code>");
        expect(off).toContain("(port 443) only");
        expect(off).toContain("Automatic follows SheepStation’s default.");
        expect(off).toContain("next time this Mac starts");
        const on = renderSettingsSectionContent(vm(), false, "network", { ...built, sheepsslAutomaticOn: true });
        expect(on).toContain("Automatic: currently on.");
      });
    });

    it("shows an explicit choice without the Automatic line, and locks it while running", () => {
      for (const choice of ["on", "off"]) {
        withPrefs({ ether: "slirp", sheepssl: choice }, () => {
          const stopped = renderSettingsSectionContent(vm(), false, "network", { ...built, sheepsslAutomaticOn: true });
          expect(stopped).toMatch(new RegExp(`<option value="${choice}" selected>`));
          expect(stopped).not.toContain("Automatic: currently");
          const running = renderSettingsSectionContent(vm(), true, "network", built);
          expect(running).toMatch(/<fieldset[^>]*disabled[^>]*>[\s\S]*id="setting-sheepssl"/);
        });
      }
    });

    it("is disabled with a reason, keeping the saved choice and adapter, off Internet (NAT)", () => {
      for (const prefs of <Record<string, string>[]>[
        { ether: "" }, { ether: "vde" }, { ether: "vde:/tmp/switch" }, { ether: "slirp", nonet: "true" },
      ]) {
        withPrefs({ ...prefs, sheepssl: "off", ethernet_adapter: "host-call" }, () => {
          const html = renderSettingsSectionContent(vm(), false, "network", built);
          expect(select(html), JSON.stringify(prefs)).toContain("disabled");
          expect(html).toContain('<option value="off" selected>Off</option>');
          expect(html).toContain("Available only with Internet (NAT) networking.");
          expect(html).toContain("The saved choice (Off) is kept for when you switch back.");
          expect(html).toMatch(/<option value="host-call"\s+selected>/);
        });
      }
      withPrefs({ ether: "vde" }, () => {
        const html = renderSettingsSectionContent(vm(), false, "network", { ...built, sheepsslAutomaticOn: true });
        expect(html).toContain('<option value="auto" selected>');
        expect(html).not.toContain("kept for when you switch back");
        expect(html).toContain("Automatic: currently off.");
      });
    });

    it("is unavailable on an engine built without SheepSSL, and waits for the engine check", () => {
      withPrefs({ ether: "slirp" }, () => {
        const without = renderSettingsSectionContent(vm(), false, "network", { ...context, sheepsslEngine: false, sheepsslAutomaticOn: true });
        expect(select(without)).toContain("disabled");
        expect(without).toContain("built without SheepSSL");
        expect(without).toContain("Automatic: currently off.");
        for (const unknown of [undefined, null]) {
          const html = renderSettingsSectionContent(vm(), false, "network", { ...context, sheepsslEngine: unknown });
          expect(select(html)).toContain("disabled");
          expect(html).toContain("Checking whether this SheepShaver engine includes SheepSSL");
          expect(html).not.toContain("Automatic: currently");
        }
      });
    });

    it("is offered on every Mac, since the bridge lives in Internet (NAT) itself", () => {
      withPrefs({ ether: "slirp" }, () => {
        const oldWorld = renderSettingsSectionContent({ ...profile(), machine_target: "oldworld" } as VmProfile,
          false, "network", built);
        expect(select(oldWorld)).not.toContain("disabled");
      });
    });

    describe("Simplify modern web pages (#47)", () => {
      const simplifySelect = (html: string) =>
        html.match(/<select class="input" id="setting-sheepssl-simplify"[^>]*>/)?.[0] ?? "";
      const group = (html: string) => {
        const start = html.indexOf('<label for="setting-sheepssl-simplify">');
        return start < 0 ? "" : html.slice(start, html.indexOf("</div>", start));
      };
      const ready = { ...context, sheepsslEngine: true, sheepsslAutomaticOn: true,
        sheepsslSimplifyEngine: true, sheepsslSimplifyAutomaticOn: true };

      it("sits under SheepSSL, defaults to Automatic, and says Automatic is on now", () => {
        withPrefs({ ether: "slirp" }, () => {
          const html = renderSettingsSectionContent(vm(), false, "network", ready);
          expect(html.indexOf('id="setting-sheepssl"')).toBeLessThan(html.indexOf('id="setting-sheepssl-simplify"'));
          const g = group(html);
          expect(g).toContain("Simplify modern web pages");
          expect(simplifySelect(html)).not.toContain("disabled");
          expect(g).toContain('<option value="auto" selected>Automatic (default)</option>');
          expect(g).toContain('<option value="on" >On</option>');
          expect(g).toContain('<option value="off" >Off</option>');
          expect(g).not.toContain('id="sheepssl-simplify-reason"');
          expect(g).toContain("Automatic: currently on.");
          expect(g).toContain("“Simplified by SheepStation · View original”");
          expect(g).toContain("not a safety filter");
          expect(g).toContain("next time this Mac starts");
          const autoOff = renderSettingsSectionContent(vm(), false, "network", { ...ready, sheepsslSimplifyAutomaticOn: false });
          expect(group(autoOff)).toContain("Automatic: currently off.");
        });
      });

      it("shows a hand-edited spelling as the choice the engine will apply", () => {
        for (const [saved, shown] of [["no", "off"], ["false", "off"], ["0", "off"], ["YES", "on"], ["1", "on"], ["junk", "auto"]]) {
          withPrefs({ ether: "slirp", sheepssl_simplify: saved }, () => {
            expect(group(renderSettingsSectionContent(vm(), false, "network", ready)), saved)
              .toMatch(new RegExp(`<option value="${shown}" selected>`));
          });
        }
        // A hand-edited SheepSSL `0` is Off, so the simplifier is greyed (the bridge will not run).
        withPrefs({ ether: "slirp", sheepssl: "0" }, () => {
          expect(simplifySelect(renderSettingsSectionContent(vm(), false, "network", ready))).toContain("disabled");
        });
      });

      it("shows an explicit choice without the Automatic line, and locks it while running", () => {
        for (const choice of ["on", "off"]) {
          withPrefs({ ether: "slirp", sheepssl_simplify: choice }, () => {
            const g = group(renderSettingsSectionContent(vm(), false, "network", ready));
            expect(g).toMatch(new RegExp(`<option value="${choice}" selected>`));
            expect(g).not.toContain("Automatic: currently");
            const running = renderSettingsSectionContent(vm(), true, "network", ready);
            expect(running).toMatch(/<fieldset[^>]*disabled[^>]*>[\s\S]*id="setting-sheepssl-simplify"/);
          });
        }
      });

      it("is greyed with a reason when SheepSSL would not run, keeping the saved choice", () => {
        const cases: [Record<string, string>, Partial<SettingsRenderContext>, string][] = [
          [{ ether: "slirp", sheepssl: "off", sheepssl_simplify: "off" }, {}, "Applies only while SheepSSL secure web is on. The saved choice (Off) is kept."],
          [{ ether: "slirp", sheepssl_simplify: "on" }, { sheepsslAutomaticOn: false }, "Applies only while SheepSSL secure web is on. The saved choice (On) is kept."],
          [{ ether: "vde", sheepssl: "on", sheepssl_simplify: "off" }, {}, "Available only with Internet (NAT) networking. The saved choice (Off) is kept."],
          [{ ether: "slirp", nonet: "true" }, {}, "Available only with Internet (NAT) networking."],
          [{ ether: "slirp" }, { sheepsslEngine: false }, "built without SheepSSL"],
          [{ ether: "slirp" }, { sheepsslSimplifyEngine: false }, "cannot simplify web pages"],
          [{ ether: "slirp" }, { sheepsslSimplifyEngine: null }, "Checking whether this SheepShaver engine can simplify web pages"],
          [{ ether: "slirp" }, { sheepsslSimplifyEngine: undefined }, "Checking whether this SheepShaver engine can simplify web pages"],
        ];
        for (const [prefs, over, reason] of cases) {
          withPrefs(prefs, () => {
            const html = renderSettingsSectionContent(vm(), false, "network", { ...ready, ...over });
            expect(simplifySelect(html), JSON.stringify([prefs, over])).toContain("disabled");
            expect(group(html)).toContain(reason);
            if (prefs.sheepssl_simplify) {
              expect(group(html)).toContain(`<option value="${prefs.sheepssl_simplify}" selected>`);
            } else if (over.sheepsslSimplifyEngine === false || over.sheepsslEngine === false || prefs.nonet) {
              expect(group(html)).toContain("Automatic: currently off.");
            }
          });
        }
        // An explicit SheepSSL On with Automatic off still enables it.
        withPrefs({ ether: "slirp", sheepssl: "on" }, () => {
          const html = renderSettingsSectionContent(vm(), false, "network", { ...ready, sheepsslAutomaticOn: false });
          expect(simplifySelect(html)).not.toContain("disabled");
          expect(group(html)).toContain("Automatic: currently on.");
        });
      });
    });
  });

  describe("SheepStation PDF printer setting", () => {
    const withPrefs = (prefs: Record<string, string>, fn: () => void) => {
      const mocked = vi.mocked(getPref);
      const previous = mocked.getMockImplementation();
      mocked.mockImplementation((key) => prefs[key] ?? "");
      try {
        fn();
      } finally {
        if (previous) mocked.mockImplementation(previous);
        else mocked.mockReset();
      }
    };
    const printerSelect = (html: string) => html.match(/<select class="input" id="setting-printer"[^>]*>/)?.[0] ?? "";

    it("enables the PDF printer under Internet (NAT) and reports Ghostscript status", () => {
      withPrefs({ ether: "slirp" }, () => {
        const withSystemGs = renderSettingsSectionContent(profile(), false, "network", {
          ...context,
          printerEngine: true,
          ghostscriptAvailable: true,
          ghostscriptSource: "system",
          defaultPrinterDir: "/Users/test/Documents/SheepStation Prints",
        });
        expect(printerSelect(withSystemGs)).not.toContain("disabled");
        expect(withSystemGs).toContain("PDF (Ghostscript found on this Mac)");
        expect(withSystemGs).not.toContain("data-action=\"install-pdf-converter\"");
        expect(withSystemGs).not.toContain("data-action=\"remove-pdf-converter\"");
        expect(withSystemGs).toContain("/Users/test/Documents/SheepStation Prints");
        expect(withSystemGs).not.toContain('id="printer-reason"');

        const withManagedGs = renderSettingsSectionContent(profile(), false, "network", {
          ...context,
          printerEngine: true,
          ghostscriptAvailable: true,
          ghostscriptSource: "managed",
          ghostscriptManagedInstalled: true,
          ghostscriptVersion: "10.08.0",
        });
        expect(withManagedGs).toContain("PDF (SheepStation PDF converter 10.08.0 installed)");
        expect(withManagedGs).toContain("data-action=\"remove-pdf-converter\"");

        const noGsWithInstaller = renderSettingsSectionContent(profile(), false, "network", {
          ...context,
          printerEngine: true,
          ghostscriptAvailable: false,
          ghostscriptSource: "none",
          ghostscriptInstallerAvailable: true,
          ghostscriptVersion: "10.08.0",
          ghostscriptInstallerBytes: 12355736,
        });
        expect(noGsWithInstaller).toContain("PostScript only");
        expect(noGsWithInstaller).toContain("data-action=\"install-pdf-converter\"");
        expect(noGsWithInstaller).toContain("Install PDF Converter");

        const noGsUnpinned = renderSettingsSectionContent(profile(), false, "network", {
          ...context,
          printerEngine: true,
          ghostscriptAvailable: false,
          ghostscriptSource: "none",
          ghostscriptInstallerAvailable: false,
        });
        expect(noGsUnpinned).toContain("PostScript only");
        expect(noGsUnpinned).toContain("brew install ghostscript");
        expect(noGsUnpinned).not.toContain("data-action=\"install-pdf-converter\"");

        // Host-wide Install / Remove PDF Converter controls stay outside the running-Mac
        // disabled fieldset so users can install the converter while Mac OS 9 is running.
        const runningInstall = renderSettingsSectionContent(profile(), true, "network", {
          ...context,
          printerEngine: true,
          ghostscriptAvailable: false,
          ghostscriptSource: "none",
          ghostscriptInstallerAvailable: true,
          ghostscriptVersion: "10.08.0",
        });
        const lockedPart = runningInstall.match(/<fieldset[^>]*disabled[^>]*>([\s\S]*?)<\/fieldset>/)?.[1] ?? "";
        expect(lockedPart).toContain('id="setting-printer"');
        expect(lockedPart).not.toContain('id="setting-printer_open_preview"');
        expect(lockedPart).not.toContain('id="btn-install-pdf-converter"');
        expect(runningInstall).toContain('id="setting-printer_open_preview"');
        expect(runningInstall).toContain('id="btn-install-pdf-converter"');
      });
    });

    it("shows a note and disables controls when networking is not Internet (NAT) or engine lacks capability", () => {
      withPrefs({ ether: "vde" }, () => {
        const vde = renderSettingsSectionContent(profile(), false, "network", {
          ...context,
          printerEngine: true,
          ghostscriptAvailable: true,
        });
        expect(printerSelect(vde)).toContain("disabled");
        expect(vde).toContain("Available only with Internet (NAT) networking.");
      });
      withPrefs({ ether: "slirp" }, () => {
        const unbuilt = renderSettingsSectionContent(profile(), false, "network", {
          ...context,
          printerEngine: false,
          ghostscriptAvailable: true,
        });
        expect(printerSelect(unbuilt)).toContain("disabled");
        expect(unbuilt).toContain("built without the PDF printer");
      });
    });
  });

  it("does not show the 9.2.2 note on an Old World Mac", () => {
    const html = renderSettingsSectionContent({ ...profile(), machine_target: "oldworld" } as VmProfile, false, "network", context);
    expect(html).not.toContain("network-922-note");
    expect(html).not.toContain("setting-ethernet-adapter");
    const classic = renderSettingsSectionContent({ ...profile(), system_architecture: "newclassic" }, false, "network", context);
    expect(classic).not.toContain("setting-ethernet-adapter");
  });
});


describe("structured hardware editors", () => {
  it("keeps the running Advanced lock once and app-wide navigation outside it", () => {
    const html = renderSettingsSectionContent(profile(), true, "advanced", { ...context, developerTools: true });
    expect([...html.matchAll(/class="configuration-lock-note"/g)]).toHaveLength(1);
    const lockedFields = [...html.matchAll(/<fieldset[^>]*disabled[^>]*>([\s\S]*?)<\/fieldset>/g)].map((match) => match[1]);
    expect(lockedFields.join("")).toContain('id="setting-jitcache"');
    expect(lockedFields.join("")).toContain('id="setting-ignoreillegal"');
    for (const fields of lockedFields) {
      expect(fields).not.toContain('data-action="open-app-settings"');
      expect(fields).not.toContain('data-action="settings-help"');
    }
    expect(html).toContain('data-action="open-app-settings"');
  });

  it("keeps selected experimental display limitations in the main editor", () => {
    const html = renderSettingsSectionContent({ ...profile(), r100_graphics: true }, false, "display", context);
    expect(outsideFolds(html)).toContain("Experimental 2D only, no 3D");
    expect(outsideFolds(html)).toContain("Requires ATY,Rage6ag");
    expect(outsideFolds(html)).toContain("Repaints may be incomplete or the driver may wait");
    expect(html).toContain('data-help="graphics-adapters"');
  });

  it("uses one stable help target per topic on each editor", () => {
    for (const section of ["display", "advanced"]) {
      const html = renderSettingsSectionContent({ ...profile(), ati_graphics: true }, true, section, { ...context, developerTools: true });
      const ids = [...html.matchAll(/id="(settings-help-[^"]+)"/g)].map((match) => match[1]);
      expect(ids.length).toBeGreaterThan(0);
      expect(new Set(ids).size).toBe(ids.length);
      for (const key of [...html.matchAll(/data-help="([^"]+)"/g)].map((match) => match[1])) {
        expect(settingsHelpContent(key)?.body).toBeTruthy();
      }
    }
    expect(settingsHelpContent("__proto__")).toBeUndefined();
  });
});

describe("preference availability by launch path", () => {
  const expert = { ...context, developerTools: true };
  const supported: VmProfile = { ...profile(), os_target: "macos922", media_rom: mediaRom };
  const legacyControls = ["altivec", "gfxaccel", "seriala", "serialb"];

  function editors(vm: VmProfile, running = false): string {
    return ["display", "advanced"].map(section =>
      renderSettingsSectionContent(vm, running, section, expert)).join("");
  }

  it.each([false, true])("omits inactive controls on the detected v02.28 ROM (running=%s)", (running) => {
    const html = editors(supported, running);
    for (const id of [...legacyControls, "bootdriver", "ignoresegv", "jit68k"]) {
      expect(html).not.toContain(`id="setting-${id}"`);
    }
    expect(html).not.toContain("CD-ROM bootstrap (-62)");
    expect(html).toContain("starts from its configured startup media");
    expect(html).toContain("The Mac OS 9.2.2 ROM advertises AltiVec directly.");
    expect(html).toContain("Host serial port mapping is unavailable");
    expect(html).toContain('id="setting-keyboardtype"');
    expect(html).toContain("The native Cuda keyboard uses a fixed type.");
    expect(html).toContain('id="setting-ignoreillegal"');
    expect(html).toContain('id="setting-graphics-adapter"');
  });

  it.each([
    ["v02.27", { ...supported, media_rom: { ...mediaRom, family: "v02.27" } }],
    ["unknown ROM", { ...supported, media_rom: null }],
    ["override with cached v02.28", { ...supported, rom_override: "/roms/custom.rom" }],
    ["New Classic", { ...supported, system_architecture: "newclassic" }],
  ] satisfies [string, VmProfile][])("keeps advanced controls on %s", (_name, vm) => {
    const html = editors(vm);
    for (const id of [...legacyControls, "keyboardtype"]) {
      expect(html).toContain(`id="setting-${id}"`);
    }
    expect(html).toContain("CD-ROM bootstrap (-62)");
    expect(html).not.toContain('id="setting-ignoresegv"');
    expect(html).not.toContain('id="setting-jit68k"');
  });

  it("keeps selectable Old World controls and their stored values", () => {
    const stored: Record<string, string> = {
      altivec: "false", gfxaccel: "false", seriala: "/dev/tty.test", serialb: "/dev/tty.other",
      bootdriver: "-62", ignoresegv: "false", keyboardtype: "7", jit68k: "true",
    };
    const prefs = vi.mocked(getPref);
    const previous = prefs.getMockImplementation();
    prefs.mockImplementation(key => stored[key] ?? "");
    try {
      const html = editors({ ...supported, machine_target: "oldworld", media_rom: null });
      for (const id of ["altivec", "gfxaccel", "ignoresegv"]) {
        const select = html.match(new RegExp(`id="setting-${id}"[^>]*>([\\s\\S]*?)</select>`));
        expect(select?.[1]).toContain('<option value="false" selected>');
      }
      expect(html).toContain('id="setting-seriala" value="/dev/tty.test"');
      expect(html).toContain('id="setting-serialb" value="/dev/tty.other"');
      expect(html).toContain('id="setting-keyboardtype" value="7"');
      expect(html).toContain('id="setting-bootdriver"');
      expect(html).toContain('<option value="-62" selected>CD-ROM');
      expect(html).not.toContain('id="setting-jit68k"');
    } finally {
      prefs.mockImplementation(previous ?? (() => ""));
    }
  });
});


describe("graphics adapter settings", () => {
  it("retires the startup Ask/Remember selector and locks the adapter choice while running", () => {
    const stopped = renderSettingsSectionContent(profile(), false, "display", context);
    expect(stopped).not.toContain('id="setting-graphics-choice"');
    expect(stopped).toContain('<optgroup label="Deprecated">');
    expect(stopped).toContain('<option value="sheepstation" >SheepStation Display (default)</option>');
    expect(stopped).toContain('<option value="default" selected>Standard Display (deprecated)</option>');
    expect(stopped).toContain('<option value="rage128" >ATI Rage 128 Pro (deprecated)</option>');
    expect(stopped).toContain('<option value="r100" >Radeon R100 (experimental, deprecated)</option>');
    const adapterBlock = stopped.match(/<select[^>]*id="setting-graphics-adapter"[\s\S]*?<\/div>/)?.[0] ?? "";
    expect(adapterBlock).not.toContain("—");
    const running = renderSettingsSectionContent(profile(), true, "display", context);
    expect(running).toMatch(/id="setting-graphics-adapter"[^>]*disabled/);
  });

  it("offers sheepstation as default in Display settings with deprecated optgroup and keeps conflict detection", () => {
    const publicDefault = renderSettingsSectionContent(
      { ...profile(), ati_graphics: false, r100_graphics: false },
      false,
      "display",
      { ...context, developerTools: false },
    );
    expect(publicDefault).toContain('<option value="sheepstation" >SheepStation Display (default)</option>');
    expect(publicDefault).not.toContain("SheepStation Display: development");
    expect(publicDefault).toContain('<option value="default" selected>Standard Display (deprecated)</option>');

    const devDefault = renderSettingsSectionContent(
      { ...profile(), ati_graphics: false, r100_graphics: false },
      false,
      "display",
      { ...context, developerTools: true },
    );
    expect(devDefault).toContain('value="sheepstation"');

    const storedSheepStation = renderSettingsSectionContent(
      {
        ...profile(),
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "sheepstation",
        graphics_policy_version: 1,
      },
      false,
      "display",
      { ...context, developerTools: false },
    );
    expect(storedSheepStation).toContain('<option value="sheepstation" selected>');
    expect(storedSheepStation).toContain("Default for new Mac OS 9.2.2 Macs. Accelerated 2D QuickDraw, desktop and widescreen resolutions, and Follow Window Size.");
    expect(storedSheepStation).not.toContain("Development native framebuffer path");
    expect(storedSheepStation).not.toMatch(/id="setting-screen-preset"[^>]*disabled/);
    expect(storedSheepStation).toContain("Custom startup sizes belong to SheepStation Display");
    expect(storedSheepStation).not.toContain("Default graphics adapter");

    const conflicting = renderSettingsSectionContent(
      { ...profile(), ati_graphics: true, r100_graphics: false, graphics_adapter: "sheepstation" },
      false,
      "display",
      { ...context, developerTools: false },
    );
    expect(conflicting).toContain('role="alert"');
    expect(conflicting).toContain("conflict");
  });
});

describe("per-Mac mouse settings", () => {
  it("uses automatic routing and wide reports without expert mode, locked while running", () => {
    const html = renderSettingsSectionContent(profile(), true, "input", context);
    expect(html).toContain('disabled aria-describedby="input-lock-note"');
    expect(html).toContain('value="auto" selected>Standard (automatic)');
    expect(html).toContain('value="true" selected>16-bit (standard)');
    expect(renderSettingsSectionContent(profile(), false, "advanced", { ...context, developerTools: true }))
      .not.toContain('id="setting-mousebus"');
  });

  it("keeps the saved width separate from the connection choice", () => {
    let bus = "usb";
    vi.mocked(getPref).mockImplementation((key) =>
      key === "mousebus" ? bus : key === "usbmouse16bit" ? "false" : "");
    try {
      const render = () => renderSettingsSectionContent(profile(), false, "input", context);
      expect(render()).toContain('value="usb" selected>USB only');
      expect(render()).toContain('value="false" selected>8-bit (compatibility)');
      bus = "adb";
      expect(render()).toContain('value="adb" selected>ADB only');
      expect(render()).not.toContain("setting-usbmouse16bit");
      bus = "auto";
      expect(render()).toContain('value="false" selected>8-bit (compatibility)');
    } finally {
      vi.mocked(getPref).mockImplementation(() => "");
    }
  });

  it("shows ADB without USB choices on Macs without OHCI", () => {
    const macs: VmProfile[] = [
      { ...profile(), machine_target: "oldworld" },
      { ...profile(), system_architecture: "newclassic" },
    ];
    for (const mac of macs) {
      const html = renderSettingsSectionContent(mac, false, "input", context);
      expect(html).toContain("Standard (ADB)");
      expect(html).not.toContain("setting-mousebus");
      expect(html).not.toContain("setting-usbmouse16bit");
    }
  });
});

describe("release chord and same-PID restart copy in sections", () => {
  it("renders releaseChord(getPref('hotkey')) in Mouse & Keyboard auto-grab help", () => {
    const defaultHtml = renderSettingsSectionContent(profile(), false, "input", context);
    expect(defaultHtml).toContain("Ctrl+F5 releases while the window remains focused.");
    expect(defaultHtml).not.toContain("Ctrl-F5");

    vi.mocked(getPref).mockImplementation((key: string) => (key === "hotkey" ? "6" : ""));
    try {
      const customHtml = renderSettingsSectionContent(profile(), false, "input", context);
      expect(customHtml).toContain("Opt+Cmd+F5 releases while the window remains focused.");
    } finally {
      vi.mocked(getPref).mockImplementation(() => "");
    }
  });

  it("describes same-PID Restart rather than relaunching on installed combined disks", () => {
    const legacyInstalled = {
      ...profile(),
      disk_paths: ["/legacy/combined.dsk"],
      installed_partition: 7,
      active_boot_partition: 7,
    };
    const html = renderSettingsSectionContent(legacyInstalled, false, "storage", context);
    expect(html).toContain("restarts inside the same running Mac");
    expect(html).not.toContain("reopens this Mac");
  });

  it("describes the Gestalt shim and New Classic vector-register status", () => {
    const html = renderSettingsSectionContent({ ...profile(), system_architecture: "newclassic" }, false, "advanced", {
      ...context,
      developerTools: true,
    });
    expect(html).toContain("Advertises AltiVec to Mac OS when the ROM has no <code>'ppcf'</code> Gestalt selector.");
    expect(html).toContain("New Classic saves and restores AltiVec vector registers across context switches, though complex apps remain experimental.");
    expect(html).not.toContain("does not save vector registers");
  });

  it("hides the broken SDL3 Use Raw Keycodes control in Mouse & Keyboard settings", () => {
    for (const dev of [false, true]) {
      const html = renderSettingsSectionContent(profile(), false, "input", {
        ...context,
        developerTools: dev,
      });
      expect(html).not.toContain('id="setting-keycodes"');
      expect(html).not.toContain("Use Raw Keycodes");
    }
  });

  it("renders QuickTime Camera settings and Test Pattern choice without showing Disconnected", () => {
    vi.mocked(getPref).mockImplementation((key: string) =>
      key === "camera" ? "true" : key === "cameradevice" ? "__test_pattern__" : "",
    );
    try {
      const html = renderSettingsSectionContent(profile(), false, "sound", context);
      expect(html).toContain("Enabled (QuickTime Camera)");
      expect(html).toContain('<option value="__test_pattern__" selected>Test Pattern (Color Bars)</option>');
      expect(html).not.toContain("__test_pattern__ (Disconnected)");
    } finally {
      vi.mocked(getPref).mockImplementation(() => "");
    }
  });

  it("HTML-escapes newworld_boot_detail when a persistent New World disk fails startup", () => {
    const failedVm: VmProfile = {
      ...profile(),
      storage_topology: "native-separate-v1",
      newworld_boot_role: "target-failed",
      newworld_boot_detail: `<img src=x onerror="alert(1)"> & disk failed`,
    };
    const html = renderSettingsSectionContent(failedVm, false, "storage", context);
    expect(html).toContain("&lt;img src=x onerror=&quot;alert(1)&quot;&gt; &amp; disk failed");
    expect(html).not.toContain("<img src=x");
  });
});


describe("companion setup storage guidance", () => {
  it("keeps Apple-only finish and repair controls out of an active setup", () => {
    const vm = { ...profile(), storage_topology: "native-separate-v1", newworld_boot_role: "installer" as const, installer_media: "/apple.cdr", os93_setup: "pending" as const };
    const html = renderSettingsSectionContent(vm, false, "storage", context);
    expect(html).toContain("OS 9.3 setup in progress");
    expect(html).toContain("Change CD");
    expect(html).not.toContain('data-action="mark-installed"');
    expect(html).not.toContain('data-action="boot-installer-again"');
    expect(renderSettingsSectionContent({ ...vm, os93_setup: null }, false, "storage", context)).toContain('data-action="mark-installed"');
    const checking = renderSettingsSectionContent({ ...vm, os93_setup: "checking", newworld_boot_role: "installed", runtime_optical_media: "/unrelated.iso" }, true, "storage", context);
    expect(checking).toContain("If the Apple CD stays on the desktop, eject it in Finder.");
    expect(checking).not.toContain("Install SheepStation OS 9.3");
    expect(checking).not.toContain("unrelated.iso");
    expect(checking).toMatch(/data-action="insert-runtime-optical"[^>]+disabled/);
    expect(checking).toMatch(/data-action="eject-runtime-optical"[^>]+disabled/);
  });
});


it("retains normal optical controls after an interrupted installed-disk session", () => {
  const vm = { ...profile(), storage_topology: "native-separate-v1", newworld_boot_role: "installed" as const, installer_media: "/apple.cdr", os93_setup: "incomplete" as const, runtime_optical_media: "/saved.iso" };
  const html = renderSettingsSectionContent(vm, true, "storage", context);
  expect(html).toContain("saved.iso");
  expect(html).not.toContain("OS 9.3 setup CD");
  expect(html).toMatch(/data-action="insert-runtime-optical"[^>]*>Insert Disc/);
  expect(html).not.toMatch(/data-action="insert-runtime-optical"[^>]*disabled/);
  expect(html).not.toMatch(/data-action="eject-runtime-optical"[^>]*disabled/);
  expect(html).toContain("Retry with CD");
  expect(html).not.toContain("Change CD");
  expect(html).not.toContain("Install SheepStation OS 9.3");
});

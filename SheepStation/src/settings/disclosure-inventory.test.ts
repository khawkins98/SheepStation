import { beforeAll, describe, expect, it, vi } from "vitest";
import type { VmProfile } from "../shared/ipc-types.ts";
import { renderHardwarePage } from "./hardware-pages.ts";
import type { SettingsRenderContext } from "./sections.ts";

/**
 * Every labelled control, and which of the three "not now" mechanisms hides it.
 *
 * Three mechanisms used to mean "not now" -- a disclosure triangle, the app-global expert
 * flag, and a Planned fold -- and nothing about a control predicted which it got. The rule is
 * now: **disclosure** for real, supported, rarely needed; **expert mode** for emulator-internal
 * or able to break a working Mac; **Planned** for does not exist.
 *
 * This is derived from what the renderer actually emits rather than from a hand-written list,
 * so it cannot drift from the product the way a document would. See the IA spec, section 3.2.
 */

beforeAll(() => {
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

const SECTIONS = [
  "general",
  "memory",
  "system-disk",
  "work-disk",
  "optical",
  "shared-folder",
  "input",
  "network",
  "sound",
  "display",
  "pram",
  "automation",
  "storage",
  "compatibility",
  "advanced",
  "debug",
];

function context(developerTools: boolean): SettingsRenderContext {
  return {
    developerTools,
    mediaCheck: null,
    backups: new Map(),
    debugEnvVars: () => ({}),
    discLabelFor: (path) => path,
    writableVolumes: null,
  };
}

function mac(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "test.sheepvm",
    name: "Test Mac",
    rom_path: "",
    ram_mb: 256,
    disk_paths: ["/tmp/d.dsk"],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    storage_topology: "native-separate-v1",
    newworld_boot_role: "installed",
    ...over,
  } as VmProfile;
}

const inventoryMacs = [
  mac(),
  mac({ media_rom: { family: "v02.28" } as VmProfile["media_rom"] }),
  mac({ machine_target: "oldworld", storage_topology: undefined }),
];

/** Control ids emitted for a page, at a given expert-mode setting. */
function controlIds(section: string, developerTools: boolean, vm: VmProfile): Set<string> {
  const html = renderHardwarePage(vm, false, section, context(developerTools));
  return new Set([...html.matchAll(/id="(setting-[a-z0-9_-]+)"/gi)].map((m) => m[1]));
}

function allControls(developerTools: boolean): Map<string, string> {
  const found = new Map<string, string>();
  for (const vm of inventoryMacs) {
    for (const section of SECTIONS) {
      for (const id of controlIds(section, developerTools, vm)) {
        if (!found.has(id)) found.set(id, section);
      }
    }
  }
  return found;
}

describe("disclosure inventory", () => {
  it("hides nothing behind two mechanisms at once", () => {
    // Acceptance (b). A control reachable only through expert mode AND a disclosure inside it
    // is fine -- that is one route with two doors. What must not happen is the same control
    // appearing in two different places with different gates, which is what the Overview
    // duplication was.
    const off = allControls(false);
    const on = allControls(true);
    const duplicated = [...on.keys()].filter((id) => {
      const sections = new Set<string>();
      for (const vm of inventoryMacs) {
        for (const section of SECTIONS) {
          if (controlIds(section, true, vm).has(id)) sections.add(section);
        }
      }
      return sections.size > 1;
    });
    expect(duplicated, "controls emitted by more than one section").toEqual([]);
    expect(off.size).toBeGreaterThan(0);
  });

  it("puts the first-line drawing remedy in the open, not behind expert mode", () => {
    const off = allControls(false);
    expect(off.has("setting-jit")).toBe(false);
    expect(off.has("setting-sdlrender")).toBe(true);
    expect(off.get("setting-sdlrender")).toBe("compatibility");
  });

  it("keeps genuinely expert controls behind expert mode", () => {
    const off = allControls(false);
    const on = allControls(true);
    for (const id of ["setting-altivec", "setting-ignoresegv", "setting-jitcache"]) {
      expect(on.has(id), `${id} should exist with expert mode on`).toBe(true);
      expect(off.has(id), `${id} should be hidden with expert mode off`).toBe(false);
    }
    expect(renderHardwarePage(mac(), false, "display", context(false))).toContain('value="sheepstation"');
    expect(renderHardwarePage(mac(), false, "display", context(true))).toContain('value="sheepstation"');
    expect(
      renderHardwarePage(
        mac({ ati_graphics: false, r100_graphics: false, graphics_adapter: "sheepstation" }),
        false,
        "display",
        context(false),
      ),
    ).toContain('value="sheepstation"');
  });

  it("keeps a renamed Mac and disk repair reachable without expert mode", () => {
    const off = allControls(false);
    expect(off.get("setting-name")).toBe("general");
    expect(off.get("setting-auto_confirm_repair")).toBe("storage");
  });

  it("records the inventory, so a change to it is visible in review", () => {
    // Not a snapshot of formatting -- a snapshot of WHICH controls the ordinary user can
    // reach. If this list changes, the diff says so and someone decides whether it should.
    const off = [...allControls(false).entries()].map(([id, section]) => `${section}:${id}`).sort();
    expect(off).toMatchInlineSnapshot(`
      [
        "advanced:setting-bootdriver",
        "advanced:setting-cpuclock-mhz",
        "advanced:setting-cpuclock-preset",
        "advanced:setting-cpuspeed",
        "advanced:setting-disk-transfer-mode",
        "advanced:setting-system-architecture",
        "automation:setting-allow-mcp-automation",
        "compatibility:setting-machine-capability",
        "compatibility:setting-sdlrender",
        "display:setting-dynamic_resize",
        "display:setting-frameskip",
        "display:setting-gfxaccel",
        "display:setting-graphics-adapter",
        "display:setting-hosted-opengl",
        "display:setting-scale_integer",
        "display:setting-scale_nearest",
        "display:setting-screen-h",
        "display:setting-screen-preset",
        "display:setting-screen-w",
        "display:setting-seamless",
        "display:setting-video_mode_list",
        "general:setting-description",
        "general:setting-machine-type",
        "general:setting-name",
        "input:setting-hotkey",
        "input:setting-init_grab",
        "input:setting-mousebus",
        "input:setting-mousegrabramp",
        "input:setting-mousegrabscale",
        "input:setting-mousewheellines",
        "input:setting-mousewheelmode",
        "input:setting-swap_opt_cmd",
        "input:setting-usbmouse16bit",
        "memory:setting-guest-vm",
        "memory:setting-ram",
        "network:setting-ether",
        "network:setting-ethernet-adapter",
        "network:setting-fastappletalk",
        "network:setting-printer",
        "network:setting-printer_dir",
        "network:setting-printer_open_preview",
        "network:setting-sheepssl",
        "network:setting-sheepssl-simplify",
        "pram:setting-native-nvram",
        "shared-folder:setting-noclipboard",
        "sound:setting-camera_device",
        "sound:setting-camera_enabled",
        "sound:setting-nosound",
        "sound:setting-soundin",
        "sound:setting-soundindevice",
        "storage:setting-auto_confirm_repair",
        "storage:setting-nocdrom",
      ]
    `);
  });
});

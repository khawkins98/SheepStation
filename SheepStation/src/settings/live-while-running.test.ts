import { beforeAll, describe, expect, it, vi } from "vitest";
import type { VmProfile } from "../shared/ipc-types.ts";
import { renderHardwarePage } from "./hardware-pages.ts";
import type { SettingsRenderContext } from "./sections.ts";
import {
  availabilityNote,
  runningAvailability,
  sectionToShow,
  type SectionKey,
} from "./live-while-running.ts";

const ALL: SectionKey[] = [
  "general", "memory", "system-disk", "work-disk", "optical", "shared-folder",
  "input", "network", "sound", "display", "pram", "unclassic", "storage", "compatibility",
  "advanced", "debug",
];

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;").replaceAll('"', "&quot;");
        },
      };
    },
  });
});

function context(): SettingsRenderContext {
  return {
    developerTools: true,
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

describe("what a running Mac lets you change", () => {
  it("defines running availability for every shipped hardware page", () => {
    expect(ALL.every((s) => runningAvailability(s) !== undefined)).toBe(true);
  });

  /**
   * The claim is derived from the renderer, so it has to keep matching it. Pages marked
   * `needs-shutdown` must offer no live mutating controls while running, and `system-disk` and
   * `storage` must not misreport themselves as partly live.
   */
  it("matches what the shipped hardware editors actually lock", () => {
    for (const section of ALL.filter((s) => runningAvailability(s) === "needs-shutdown")) {
      if (section === "system-disk") {
        // Plain-media NewWorld locks replacement; installed native-separate renders read-only summary.
        const plainRunning = renderHardwarePage(
          mac({ storage_topology: undefined, newworld_boot_role: undefined }), true, "system-disk", context());
        expect(plainRunning).toContain("disabled");
        expect(renderHardwarePage(mac(), true, "system-disk", context())).not.toContain('data-action="mark-installed"');
        continue;
      }
      const running = renderHardwarePage(mac(), true, section, context());
      expect(running, `${section} claims to need a shutdown`).toContain("disabled");
    }
    expect(runningAvailability("system-disk")).toBe("needs-shutdown");
    expect(runningAvailability("storage")).toBe("needs-shutdown");
  });

  it("classifies general as live and partly-live pages honestly", () => {
    expect(runningAvailability("general")).toBe("live");
    expect(availabilityNote("general")).toBeNull();
    const general = renderHardwarePage(mac(), true, "general", context());
    expect(general).toContain('id="setting-name"');
    expect(general).toContain('id="setting-description"');
    expect(general).not.toContain("disabled");

    expect(runningAvailability("display")).toBe("partly-live");
    expect(renderHardwarePage(mac(), true, "display", context())).toContain("Refresh rate applies live");
    expect(runningAvailability("work-disk")).toBe("partly-live");
    expect(runningAvailability("optical")).toBe("partly-live");
    expect(runningAvailability("network")).toBe("partly-live");
    expect(runningAvailability("unclassic")).toBe("partly-live");
    expect(runningAvailability("shared-folder")).toBe("partly-live");
    expect(renderHardwarePage(mac(), true, "shared-folder", context())).toContain('data-action="add-extfs-root"');
    expect(runningAvailability("memory")).toBe("partly-live");
    expect(runningAvailability("advanced")).toBe("partly-live");
    const advancedRunning = renderHardwarePage(mac(), true, "advanced", context());
    expect(advancedRunning).toContain('id="setting-cpuspeed"');
    expect(advancedRunning).not.toMatch(/id="setting-cpuspeed"[^>]*disabled/);
  });

  it("distinguishes editable-but-not-yet-effective from cannot-change", () => {
    expect(runningAvailability("debug")).toBe("next-start");
    expect(availabilityNote("debug")).toContain("next time this Mac starts");
    expect(renderHardwarePage(mac(), true, "debug", context())).not.toContain("<fieldset disabled");
  });

  it("says what each state means in the panel's own words", () => {
    expect(availabilityNote("input")).toContain("Shut this Mac down");
    expect(availabilityNote("display")).toContain("need this Mac shut down");
  });
});

describe("which section the panel shows", () => {
  it("keeps the chosen section when it is still reachable", () => {
    expect(sectionToShow("display", ALL)).toBe("display");
  });

  it("falls back when an earlier section is absent (such as debug with expert mode off)", () => {
    const withoutDebug = ALL.filter((s) => s !== "debug");
    expect(sectionToShow("debug", withoutDebug)).toBe(withoutDebug[0]);
  });

  it("reports nothing rather than rendering an empty pane", () => {
    expect(sectionToShow("input", [])).toBeNull();
  });
});

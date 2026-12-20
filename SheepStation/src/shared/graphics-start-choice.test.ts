import { describe, expect, it } from "vitest";
import {
  NEW_MAC_DEFAULT_GRAPHICS_ADAPTER,
  asksForGraphics,
  currentGraphicsAdapter,
  graphicsAdapterRecordConflict,
  isGraphicsAdapter,
  offersSheepStationAdapter,
  renderGraphicsStartChoice,
  wizardDisplaySummary,
  wizardTargetSummary,
} from "./graphics-start-choice.ts";

describe("fresh-start graphics choice", () => {
  it("retires the pre-start chooser modal and defaults new Macs to sheepstation", () => {
    expect(NEW_MAC_DEFAULT_GRAPHICS_ADAPTER).toBe("sheepstation");
    expect(asksForGraphics({ machine_target: "newworld" })).toBe(false);
    expect(asksForGraphics({ machine_target: "newworld", graphics_choice_remembered: false })).toBe(false);
    expect(asksForGraphics({ machine_target: "newworld", graphics_choice_remembered: true })).toBe(false);
    expect(asksForGraphics({ machine_target: "oldworld" })).toBe(false);
    expect(asksForGraphics({ machine_target: "newworld", hosted_opengl: true })).toBe(false);
  });

  it("preselects the actual adapter, never infers sheepstation from false legacy bits, and preserves experimental choices", () => {
    expect(currentGraphicsAdapter({ ati_graphics: false })).toBe("default");
    expect(currentGraphicsAdapter({ ati_graphics: false, r100_graphics: false, graphics_adapter: null })).toBe("default");
    expect(currentGraphicsAdapter({ ati_graphics: true })).toBe("rage128");
    expect(currentGraphicsAdapter({ ati_graphics: true, r100_graphics: true })).toBe("r100");
    expect(
      currentGraphicsAdapter({
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "sheepstation",
      }),
    ).toBe("sheepstation");
    // Conflicting boolean override must not silently masquerade as a clean sheepstation profile.
    expect(
      currentGraphicsAdapter({
        ati_graphics: true,
        r100_graphics: false,
        graphics_adapter: "sheepstation",
      }),
    ).toBe("rage128");

    expect(renderGraphicsStartChoice("r100")).toContain('value="r100" checked');
    expect(renderGraphicsStartChoice("default")).not.toContain('value="r100"');
    expect(renderGraphicsStartChoice("rage128")).toContain('value="rage128" checked');
  });

  it("offers sheepstation first as the new-Mac default, marks standard/rage128 deprecated, and keeps r100 hidden", () => {
    for (const current of ["default", "rage128", "r100"] as const) {
      expect(offersSheepStationAdapter(current, false)).toBe(true);
      const html = renderGraphicsStartChoice(current);
      expect(html).toContain('value="sheepstation"');
      expect(html).toContain("Default for new Mac OS 9.2.2 Macs. Accelerated 2D QuickDraw, desktop and widescreen resolutions, Follow Window Size, and optional Hosted OpenGL Preview via Guest Tools.");
      expect(html).toContain("Standard Display (deprecated)");
      expect(html).toContain("ATI Rage 128 Pro (deprecated)");
      expect(html).not.toContain("Development");
      expect(html).not.toContain("—");
      expect(html.indexOf('value="sheepstation"')).toBeLessThan(html.indexOf('value="default"'));
      expect(renderGraphicsStartChoice(current, { developerTools: false })).toContain('value="sheepstation"');
      expect(renderGraphicsStartChoice(current, { developerTools: true })).toContain('value="sheepstation"');
      if (current !== "r100") {
        expect(html).not.toContain('value="r100"');
      }
    }
    expect(offersSheepStationAdapter("sheepstation", false)).toBe(true);
    expect(renderGraphicsStartChoice("sheepstation", { developerTools: false })).toContain(
      'value="sheepstation" checked',
    );
    expect(
      renderGraphicsStartChoice("rage128", { developerTools: false, rawStoredAdapter: "sheepstation" }),
    ).toContain('value="sheepstation"');
  });

  it("flags conflicting and unknown persisted adapter records with a repair prompt", () => {
    expect(isGraphicsAdapter("sheepstation")).toBe(true);
    expect(isGraphicsAdapter("voodoo")).toBe(false);

    expect(
      graphicsAdapterRecordConflict({
        machine_target: "newworld",
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "sheepstation",
        graphics_policy_version: 1,
      }),
    ).toBeNull();
    expect(
      graphicsAdapterRecordConflict({
        machine_target: "newworld",
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "default",
        graphics_policy_version: 1,
      }),
    ).toBeNull();
    expect(
      graphicsAdapterRecordConflict({
        machine_target: "oldworld",
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "default",
        graphics_policy_version: 0,
      }),
    ).toBeNull();
    for (const adapter of ["sheepstation", "default"] as const) {
      expect(
        graphicsAdapterRecordConflict({
          machine_target: "newworld",
          ati_graphics: false,
          r100_graphics: false,
          graphics_adapter: adapter,
          graphics_policy_version: 0,
        }),
      ).toContain("conflict");
    }
    expect(
      currentGraphicsAdapter({
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "sheepstation",
        graphics_policy_version: 0,
      }),
    ).toBe("default");
    expect(
      graphicsAdapterRecordConflict({
        machine_target: "newworld",
        ati_graphics: true,
        r100_graphics: false,
        graphics_adapter: "sheepstation",
      }),
    ).toContain("conflict");
    expect(
      graphicsAdapterRecordConflict({
        machine_target: "newworld",
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "unknown-gpu",
      }),
    ).toContain("unrecognized");
    expect(
      graphicsAdapterRecordConflict({
        machine_target: "newworld",
        ati_graphics: true,
        r100_graphics: true,
      }),
    ).toContain("both");
    expect(
      graphicsAdapterRecordConflict({
        machine_target: "oldworld",
        ati_graphics: false,
        r100_graphics: false,
        graphics_adapter: "sheepstation",
      }),
    ).toContain("Old World");
  });

  it("formats Wizard Review target and display summaries for every typed adapter", () => {
    expect(wizardTargetSummary("Mac OS 9.2.2")).toBe("Mac OS 9.2.2 · SheepStation Display");
    expect(wizardDisplaySummary("newworld", "1024 × 768")).toBe(
      "SheepStation Display · Windowed 1024 × 768",
    );
    expect(wizardTargetSummary("Mac OS 9.2.2", "rage128")).toBe("Mac OS 9.2.2 · ATI Rage 128 Pro Ps");
    expect(wizardTargetSummary("Mac OS 9.2.2", "sheepstation")).toBe("Mac OS 9.2.2 · SheepStation Display");
    expect(wizardTargetSummary("Mac OS 9.2.2", "default")).toBe("Mac OS 9.2.2 · Standard Display");
    expect(wizardTargetSummary("Mac OS 9.2.2", "r100")).toBe("Mac OS 9.2.2 · ATI Radeon R100");

    expect(wizardDisplaySummary("oldworld", "800 × 600", "rage128")).toBe("Windowed 800 × 600");
    expect(wizardDisplaySummary("newworld", "800 × 600", "rage128")).toBe(
      "ATI Rage 128 · choose the screen size in Mac OS Monitors",
    );
    expect(wizardDisplaySummary("newworld", "1024 × 768", "sheepstation")).toBe(
      "SheepStation Display · Windowed 1024 × 768",
    );
    expect(wizardDisplaySummary("newworld", "1024 × 768", "default")).toBe(
      "Standard Display · Windowed 1024 × 768",
    );
    expect(wizardDisplaySummary("newworld", "1024 × 768", "r100")).toBe(
      "ATI Radeon R100 · fixed 640 × 480",
    );
  });
});

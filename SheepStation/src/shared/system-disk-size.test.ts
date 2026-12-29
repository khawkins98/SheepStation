import { describe, expect, it } from "vitest";
import {
  DEFAULT_SYSTEM_DISK_GIB,
  FALLBACK_SYSTEM_DISK_GIB_CHOICES,
  acceptSystemDiskChoices,
  normalizeSystemDiskGiB,
  replaceCapacitySummary,
  systemDiskSizeNote,
  systemDiskSizeOptions,
} from "./system-disk-size.ts";

describe("system disk size choice", () => {
  const choices = [2, 4, 8];

  it("defaults to 4 GiB and offers it", () => {
    expect(DEFAULT_SYSTEM_DISK_GIB).toBe(4);
    expect(FALLBACK_SYSTEM_DISK_GIB_CHOICES).toContain(DEFAULT_SYSTEM_DISK_GIB);
  });

  it("keeps an offered size and replaces anything else with the default", () => {
    expect(normalizeSystemDiskGiB(8, choices)).toBe(8);
    expect(normalizeSystemDiskGiB("2", choices)).toBe(2);
    for (const bad of [3, "16", "", null, undefined, NaN, -4, "lots"]) {
      expect(normalizeSystemDiskGiB(bad, choices)).toBe(4);
    }
    // A list without the default falls back to its smallest entry, never an unoffered size.
    expect(normalizeSystemDiskGiB(9, [2, 8])).toBe(2);
  });

  it("accepts only a sane backend list", () => {
    expect(acceptSystemDiskChoices([8, 2, 4])).toEqual([2, 4, 8]);
    for (const bad of [[], null, "4", [4, 0], [4, 2.5], [4, "8"]]) {
      expect(acceptSystemDiskChoices(bad)).toBe(FALLBACK_SYSTEM_DISK_GIB_CHOICES);
    }
  });

  it("renders the options with the selection and the default marked", () => {
    const html = systemDiskSizeOptions(choices, 8);
    expect(html).toContain('<option value="8" selected>8 GiB</option>');
    expect(html).toContain("4 GiB (default)");
    expect((html.match(/<option/g) || []).length).toBe(3);
  });

  it("explains sparse growth and names the largest size as tested, not a Mac OS limit", () => {
    const note = systemDiskSizeNote(choices);
    expect(note).toContain("grows only as Mac OS uses it");
    expect(note).toContain("8 GiB is the largest size SheepStation has tested");
    expect(note).toContain("Work Disk");
    // #2649: startup time does not depend on size on a cleanly shut down disk; do not claim it.
    expect(note).not.toMatch(/slow|minute/i);
    expect(note).not.toMatch(/first 8 ?GB|can only start/i);
  });

  it("swaps the capacity sentence for the chosen size", () => {
    const detail = "SheepStation will use the ROM on this disc (v02.28). System disk: starts small and can grow to 2 GiB. …";
    expect(replaceCapacitySummary(detail, "System disk: starts small and can grow to 8 GiB. …"))
      .toBe("SheepStation will use the ROM on this disc (v02.28). System disk: starts small and can grow to 8 GiB. …");
    expect(replaceCapacitySummary("Ready.", "System disk: 8 GiB")).toBe("Ready. System disk: 8 GiB");
  });
});

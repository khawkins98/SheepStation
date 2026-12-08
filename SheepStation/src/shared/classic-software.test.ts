import { describe, expect, it } from "vitest";
import type { ClassicSoftwareEntry } from "./ipc-types.ts";
import {
  classicSoftwareItemBadges,
  classicSoftwareKindBadge,
  classicSoftwareLinkOutBadge,
  classicSoftwareSelectionSummary,
  defaultClassicSoftwareSelection,
  formatClassicSoftwareSize,
  groupClassicSoftwareEntries,
  selectedClassicSoftwareIds,
} from "./classic-software.ts";

function entry(over: Partial<ClassicSoftwareEntry> = {}): ClassicSoftwareEntry {
  return {
    id: "graphicconverter",
    title: "GraphicConverter 5.9.5",
    kind: "app",
    credit: "Lemke Software",
    description: "Browse, edit, and convert images in Classic Mac OS.",
    default_selected: true,
    license: "Freeware (Classic)",
    size_bytes: 6_605_593,
    source: "publisher",
    url: "https://www.lemkesoft.org/files/old_gc/gc595usclassic.sit",
    selectable: true,
    ...over,
  };
}

describe("classic software grouping and selection", () => {
  const catalog: ClassicSoftwareEntry[] = [
    entry({ id: "gc", title: "GraphicConverter 5.9.5", kind: "app", default_selected: true, size_bytes: 6_605_593 }),
    entry({ id: "bbedit", title: "BBEdit Lite", kind: "app", default_selected: false, size_bytes: 1_572_864 }),
    entry({
      id: "scrollability",
      title: "Scrollability",
      kind: "control-panel",
      default_selected: true, // Even if a manifest ever sets true, add-ons stay opt-in.
      size_bytes: 256_000,
    }),
    entry({
      id: "windowshade",
      title: "WindowShade X Classic",
      kind: "extension",
      default_selected: false,
      size_bytes: 128_000,
    }),
    entry({
      id: "office98",
      title: "ClarisWorks 5",
      kind: "link-out",
      credit: "Apple / Claris",
      default_selected: false,
      license: "Abandonware",
      size_bytes: null,
      source: "macintosh-garden",
      url: "https://macintoshgarden.org/apps/clarisworks-50",
      selectable: false,
    }),
  ];

  it("partitions apps, system add-ons, and manual link-outs cleanly", () => {
    const groups = groupClassicSoftwareEntries(catalog);
    expect(groups.apps.map((e) => e.id)).toEqual(["gc", "bbedit"]);
    expect(groups.addons.map((e) => e.id)).toEqual(["scrollability", "windowshade"]);
    expect(groups.linkOuts.map((e) => e.id)).toEqual(["office98"]);
  });

  it("pre-selects only default Classic Applications and keeps add-ons unchecked", () => {
    const initial = defaultClassicSoftwareSelection(catalog);
    expect([...initial]).toEqual(["gc"]);
    expect(initial.has("bbedit")).toBe(false);
    expect(initial.has("scrollability")).toBe(false);
    expect(initial.has("windowshade")).toBe(false);
    expect(initial.has("office98")).toBe(false);
  });

  it("never passes link-out IDs into selected staging IDs", () => {
    const chosen = selectedClassicSoftwareIds(catalog, new Set(["gc", "windowshade", "office98"]));
    expect(chosen).toEqual(["gc", "windowshade"]);
  });

  it("formats sizes, badges, and selection summaries cleanly", () => {
    expect(formatClassicSoftwareSize(null)).toBeNull();
    expect(formatClassicSoftwareSize(0)).toBeNull();
    expect(formatClassicSoftwareSize(512)).toBe("1 KB");
    expect(formatClassicSoftwareSize(256_000)).toBe("250 KB");
    expect(formatClassicSoftwareSize(6_605_593)).toBe("6.3 MB");

    expect(classicSoftwareKindBadge("app")).toBeNull();
    expect(classicSoftwareKindBadge("control-panel")).toBe("Control Panel");
    expect(classicSoftwareKindBadge("extension")).toBe("Extension");

    expect(classicSoftwareItemBadges(catalog[0])).toEqual(["Freeware (Classic)", "6.3 MB"]);
    expect(classicSoftwareItemBadges(catalog[2])).toEqual(["Control Panel", "Freeware (Classic)", "250 KB"]);
    expect(classicSoftwareLinkOutBadge(catalog[4])).toBe("Hosted by Macintosh Garden");

    expect(classicSoftwareSelectionSummary(catalog, new Set())).toBe("No items selected");
    expect(classicSoftwareSelectionSummary(catalog, new Set(["gc"]))).toBe("1 item selected · 6.3 MB");
    expect(classicSoftwareSelectionSummary(catalog, new Set(["gc", "bbedit"]))).toBe("2 items selected · 7.8 MB");
  });
});

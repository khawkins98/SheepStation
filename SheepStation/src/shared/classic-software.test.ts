import { describe, expect, it } from "vitest";
import catalogModalTs from "../library/catalog-modal.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import type { ClassicSoftwareEntry } from "./ipc-types.ts";
import {
  SOFTWARE_LIBRARY_TABS,
  classicSoftwareItemBadges,
  classicSoftwareKindBadge,
  classicSoftwareLinkOutBadge,
  classicSoftwareOccupiedNotice,
  classicSoftwarePrepareButtonLabel,
  classicSoftwareSelectionMatchesDefaults,
  classicSoftwareTabSelectionSummary,
  defaultClassicSoftwareSelection,
  formatClassicSoftwareSize,
  groupClassicSoftwareEntries,
  identifyFailedClassicSoftwareItem,
  isOpticalDriveOccupiedError,
  isSelectableSoftwareTab,
  resolveInitialClassicSoftwareSelection,
  resolveInitialSoftwareLibraryTab,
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
      id: "gizmo-theme",
      title: "Gizmo",
      kind: "theme",
      credit: "Apple / Mac OS 8.5",
      description: "Playful blue-and-silver Appearance theme.",
      default_selected: true,
      license: "Freeware",
      size_bytes: 524_288,
    }),
    entry({
      id: "hi-tech-theme",
      title: "Hi-Tech",
      kind: "theme",
      credit: "Apple / Mac OS 8.5",
      description: "Metallic industrial Appearance theme.",
      default_selected: false,
      license: "Freeware",
      size_bytes: 393_216,
    }),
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

  it("partitions apps, themes, system add-ons, and manual link-outs cleanly", () => {
    const groups = groupClassicSoftwareEntries(catalog);
    expect(groups.apps.map((e) => e.id)).toEqual(["gc", "bbedit"]);
    expect(groups.themes.map((e) => e.id)).toEqual(["gizmo-theme", "hi-tech-theme"]);
    expect(groups.addons.map((e) => e.id)).toEqual(["scrollability", "windowshade"]);
    expect(groups.linkOuts.map((e) => e.id)).toEqual(["office98"]);
  });

  it("pre-selects default Classic Applications and Appearance Themes while keeping add-ons unchecked", () => {
    const initial = defaultClassicSoftwareSelection(catalog);
    expect([...initial]).toEqual(["gc", "gizmo-theme"]);
    expect(initial.has("bbedit")).toBe(false);
    expect(initial.has("hi-tech-theme")).toBe(false);
    expect(initial.has("scrollability")).toBe(false);
    expect(initial.has("windowshade")).toBe(false);
    expect(initial.has("office98")).toBe(false);
  });

  it("keeps non-selectable themes out of default selection and staging IDs", () => {
    const entriesWithManualTheme: ClassicSoftwareEntry[] = [
      ...catalog,
      entry({
        id: "manual-theme",
        title: "Manual Theme",
        kind: "theme",
        default_selected: true,
        selectable: false,
      }),
    ];
    const groups = groupClassicSoftwareEntries(entriesWithManualTheme);
    expect(groups.themes.map((e) => e.id)).toEqual(["gizmo-theme", "hi-tech-theme"]);
    expect(groups.linkOuts.map((e) => e.id)).toEqual(["office98", "manual-theme"]);
    expect(defaultClassicSoftwareSelection(entriesWithManualTheme).has("manual-theme")).toBe(false);
    expect(
      selectedClassicSoftwareIds(entriesWithManualTheme, new Set(["gc", "gizmo-theme", "manual-theme"])),
    ).toEqual(["gc", "gizmo-theme"]);
  });

  it("never passes link-out IDs into selected staging IDs and includes selected themes", () => {
    const chosen = selectedClassicSoftwareIds(
      catalog,
      new Set(["gc", "hi-tech-theme", "windowshade", "office98"]),
    );
    expect(chosen).toEqual(["gc", "hi-tech-theme", "windowshade"]);
  });

  it("formats sizes, badges, and selection summaries cleanly", () => {
    expect(formatClassicSoftwareSize(null)).toBeNull();
    expect(formatClassicSoftwareSize(0)).toBeNull();
    expect(formatClassicSoftwareSize(512)).toBe("1 KB");
    expect(formatClassicSoftwareSize(256_000)).toBe("250 KB");
    expect(formatClassicSoftwareSize(6_605_593)).toBe("6.3 MB");

    expect(classicSoftwareKindBadge("app")).toBeNull();
    expect(classicSoftwareKindBadge("theme")).toBe("Appearance theme");
    expect(classicSoftwareKindBadge("control-panel")).toBe("Control Panel");
    expect(classicSoftwareKindBadge("extension")).toBe("Extension");
    expect(classicSoftwareKindBadge("link-out")).toBeNull();

    expect(classicSoftwareItemBadges(catalog[0])).toEqual(["Freeware (Classic)", "6.3 MB"]);
    expect(classicSoftwareItemBadges(catalog[2])).toEqual(["Appearance theme", "Freeware", "512 KB"]);
    expect(classicSoftwareItemBadges(catalog[4])).toEqual(["Control Panel", "Freeware (Classic)", "250 KB"]);
    expect(classicSoftwareLinkOutBadge(catalog[6])).toBe("Hosted by Macintosh Garden");

    expect(classicSoftwareTabSelectionSummary(catalog, new Set())).toBe("No items selected");
    expect(classicSoftwareTabSelectionSummary(catalog, new Set(["gc"]))).toBe("1 selected · 6.3 MB");
    expect(classicSoftwareTabSelectionSummary(catalog, new Set(["gc", "gizmo-theme"]))).toBe(
      "2 selected (Apps, Themes) · 6.8 MB",
    );
    expect(classicSoftwareTabSelectionSummary(catalog, new Set(["gc", "gizmo-theme", "windowshade", "office98"]))).toBe(
      "3 selected (Apps, Themes, Add-ons) · 6.9 MB",
    );
    expect(classicSoftwarePrepareButtonLabel(0)).toBe("Prepare & Insert Disc");
    expect(classicSoftwarePrepareButtonLabel(4)).toBe("Prepare & Insert Disc (4)");
    expect(classicSoftwarePrepareButtonLabel(0, "mount")).toBe("Prepare & Mount");
    expect(classicSoftwarePrepareButtonLabel(4, "mount")).toBe("Prepare & Mount (4)");
    expect(classicSoftwareSelectionMatchesDefaults(catalog, new Set(["gc", "gizmo-theme"]))).toBe(true);
    expect(classicSoftwareSelectionMatchesDefaults(catalog, new Set(["gc", "gizmo-theme", "office98"]))).toBe(true);
    expect(classicSoftwareSelectionMatchesDefaults(catalog, new Set(["gc"]))).toBe(false);
    expect(classicSoftwareSelectionMatchesDefaults(catalog, new Set(["gc", "gizmo-theme", "windowshade"]))).toBe(false);
  });

  it("defines the five unified Software Library tabs and initial-tab defaults", () => {
    expect(SOFTWARE_LIBRARY_TABS.map((t) => t.id)).toEqual(["apps", "themes", "addons", "games", "links"]);
    expect(SOFTWARE_LIBRARY_TABS.map((t) => t.label)).toEqual([
      "Apps",
      "Themes",
      "Add-ons",
      "Games",
      "More",
    ]);
    expect(isSelectableSoftwareTab("apps")).toBe(true);
    expect(isSelectableSoftwareTab("themes")).toBe(true);
    expect(isSelectableSoftwareTab("addons")).toBe(true);
    expect(isSelectableSoftwareTab("games")).toBe(false);
    expect(isSelectableSoftwareTab("links")).toBe(false);

    expect(resolveInitialSoftwareLibraryTab()).toBe("apps");
    expect(resolveInitialSoftwareLibraryTab({ hasFailure: false })).toBe("apps");
    expect(resolveInitialSoftwareLibraryTab({ hasFailure: true })).toBe("games");
    expect(resolveInitialSoftwareLibraryTab({ initialTab: "themes", hasFailure: true })).toBe("themes");
    expect(resolveInitialSoftwareLibraryTab({ initialTab: "apps", hasFailure: true })).toBe("apps");
  });

  it("preserves prior selectable IDs when reopening after failure and falls back to defaults otherwise", () => {
    expect([...resolveInitialClassicSoftwareSelection(catalog)]).toEqual(["gc", "gizmo-theme"]);
    expect([...resolveInitialClassicSoftwareSelection(catalog, ["hi-tech-theme", "windowshade"])]).toEqual([
      "hi-tech-theme",
      "windowshade",
    ]);
    // Link-outs and unknown IDs are stripped; if nothing selectable remains, defaults are used.
    expect([...resolveInitialClassicSoftwareSelection(catalog, ["windowshade", "office98", "unknown"])]).toEqual([
      "windowshade",
    ]);
    expect([...resolveInitialClassicSoftwareSelection(catalog, ["office98", "unknown"])]).toEqual([
      "gc",
      "gizmo-theme",
    ]);
  });
});

describe("classic software disc-swap helpers", () => {
  it("recognizes occupied optical drive errors from strings, Error instances, and message objects", () => {
    expect(
      isOpticalDriveOccupiedError("Eject the current disc inside Mac OS before inserting another disc"),
    ).toBe(true);
    expect(
      isOpticalDriveOccupiedError(
        new Error("Eject the current disc inside Mac OS before inserting another disc"),
      ),
    ).toBe(true);
    expect(
      isOpticalDriveOccupiedError({ message: "Eject the current disc before inserting another disc" }),
    ).toBe(true);
    expect(isOpticalDriveOccupiedError("Eject the current disc first.")).toBe(true);
    expect(isOpticalDriveOccupiedError("Optical tray full")).toBe(true);
    expect(isOpticalDriveOccupiedError("The tray is full — eject the disc first")).toBe(true);
  });

  it("does not misclassify removable disk refusals or unrelated failures as an ejectable disc", () => {
    expect(
      isOpticalDriveOccupiedError(
        "The removable disk is in the drive. Disconnect it while this Mac is stopped, and you can put a disc in instead.",
      ),
    ).toBe(false);
    expect(
      isOpticalDriveOccupiedError(
        "Disconnect the managed Exchange Disk before inserting a disc; both use device 1",
      ),
    ).toBe(false);
    expect(isOpticalDriveOccupiedError("Optical image is unavailable or incompatible")).toBe(false);
    expect(isOpticalDriveOccupiedError("__SHEEP_CANCELLED__")).toBe(false);
    expect(isOpticalDriveOccupiedError("")).toBe(false);
    expect(isOpticalDriveOccupiedError(null)).toBe(false);
    expect(isOpticalDriveOccupiedError(undefined)).toBe(false);
    expect(isOpticalDriveOccupiedError({})).toBe(false);
  });

  it("formats the inline occupied-drive notice with the disc title or a clean fallback", () => {
    expect(classicSoftwareOccupiedNotice("SheepStation Guest Tools")).toBe(
      "SheepStation Guest Tools is in the drive — SheepStation will build the disc now and guide the swap.",
    );
    expect(classicSoftwareOccupiedNotice("  Mac OS 9.2.2  ")).toBe(
      "Mac OS 9.2.2 is in the drive — SheepStation will build the disc now and guide the swap.",
    );
    expect(classicSoftwareOccupiedNotice(null)).toBe(
      "A disc is in the drive — SheepStation will build the disc now and guide the swap.",
    );
    expect(classicSoftwareOccupiedNotice("   ")).toBe(
      "A disc is in the drive — SheepStation will build the disc now and guide the swap.",
    );
  });
  it("identifies a failing package from CLI errors for partial-failure recovery", () => {
    const entries = [
      entry({ id: "audion", title: "Audion 3.0.2" }),
      entry({ id: "maczip", title: "MacZip 1.06" }),
    ];
    const failed = identifyFailedClassicSoftwareItem(
      "sheep classic-software stage: Audion 3.0.2: download failed: timed out",
      entries,
      ["audion", "maczip"],
    );
    expect(failed?.entry.id).toBe("audion");
    expect(failed?.reason).toBe("download failed: timed out");

    // Titles not in attemptedIds and global errors return null.
    expect(
      identifyFailedClassicSoftwareItem(
        "sheep classic-software stage: Audion 3.0.2: unexpected archive layout",
        entries,
        ["maczip"],
      ),
    ).toBeNull();
    expect(
      identifyFailedClassicSoftwareItem(
        "sheep classic-software stage: required host tool not found: unar",
        entries,
        ["audion", "maczip"],
      ),
    ).toBeNull();
  });
});

describe("unified Software Library modal wiring", () => {
  it("routes both Software Library and guest Classic Software requests to one #catalog-modal with category tabs", () => {
    expect(catalogModalTs).toContain('overlay.id = "catalog-modal"');
    expect(catalogModalTs).toContain('role="tablist"');
    expect(catalogModalTs).toContain('data-action="fetch-catalog-entry"');
    expect(catalogModalTs).toContain('id="catalog-writable"');
    expect(catalogModalTs).not.toContain('id = "classic-software-modal"');
    expect(catalogModalTs).not.toContain("async function showClassicSoftwareModal");
    expect(libraryActionsTs).toMatch(/case "show-classic-software":\s*if \(id\) await showCatalogModal\(id, \{ initialTab: "apps" \}\);/);
  });

  it("respects roving tabindex in the #catalog-modal Tab focus trap and preserves tab + selection on reopen", () => {
    expect(catalogModalTs).toContain(
      'button:not([disabled]):not([tabindex="-1"]), input:not([disabled]):not([tabindex="-1"]), a[href]:not([tabindex="-1"]), [tabindex]:not([tabindex="-1"])',
    );
    expect(catalogModalTs).toContain("void stageAndInsertClassicSoftware(vmId, chosen, close, activeTab, classicEntries);");
    expect(catalogModalTs).toContain("initialSelection: ids,");
    expect(catalogModalTs).toContain('invoke<VolumeActionResult>("attach_classic_software_volume"');
    expect(catalogModalTs).toContain("showClassicSoftwarePartialFailureModal");
    // Swap modal must never offer Force Eject & Insert underneath a mounted Finder volume (-50).
    expect(catalogModalTs).not.toContain("force-eject-insert");
  });
});

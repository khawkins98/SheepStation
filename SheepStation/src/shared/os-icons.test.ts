import { describe, expect, it } from "vitest";
import { osIconFamilyForVm, osIconFamilyFromLabel, renderOsIcon } from "./os-icons.ts";

describe("os-icons", () => {
  it("maps verified OS labels to the expected compact-Mac family", () => {
    expect(osIconFamilyFromLabel("SheepStation OS 9.3 Beta 1")).toBe("os93");
    expect(osIconFamilyFromLabel("Mac OS 9.2.2")).toBe("macos9");
    expect(osIconFamilyFromLabel("Mac OS 9.0.4")).toBe("macos9");
    expect(osIconFamilyFromLabel("Mac OS 8.6")).toBe("macos8");
    expect(osIconFamilyFromLabel("System 7.5.5")).toBe("system7");
    expect(osIconFamilyFromLabel("OS version unknown")).toBe("boot");
    expect(osIconFamilyFromLabel("")).toBeNull();
  });

  it("prefers verified upgrade status and never over-claims OS 9.3 after restore", () => {
    expect(
      osIconFamilyForVm(
        { os_version: "Mac OS 9.2.2", machine_target: "newworld" },
        { currentOsVersion: "9.3 Beta 1", alreadyUpgraded: true },
      ),
    ).toBe("os93");

    expect(
      osIconFamilyForVm(
        { os_version: "SheepStation OS 9.3 Beta 1", machine_target: "newworld" },
        { currentOsVersion: "9.2.2", alreadyUpgraded: false },
      ),
    ).toBe("macos9");

    expect(
      osIconFamilyForVm(
        { os_version: "Mac OS 9.2.2", machine_target: "newworld" },
        { currentOsVersion: "unknown", alreadyUpgraded: false },
      ),
    ).toBe("boot");
  });

  it("falls back to machine_target when os_version is unset", () => {
    expect(osIconFamilyForVm({ os_version: null, machine_target: "newworld" })).toBe("macos9");
    expect(osIconFamilyForVm({ os_version: null, machine_target: "oldworld" })).toBe("macos8");
  });

  it("renders a decorative img tagged with data-os-icon", () => {
    const html = renderOsIcon("os93", { className: "vm-row__os-icon", size: 36 });
    expect(html).toContain('class="vm-row__os-icon"');
    expect(html).toContain('data-os-icon="os93"');
    expect(html).toContain('aria-hidden="true"');
    expect(html).toContain('width="36" height="36"');
  });
});

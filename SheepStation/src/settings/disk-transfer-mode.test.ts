import { describe, expect, it } from "vitest";
import {
  normalizeDiskTransferMode,
  renderDiskTransferModeControls,
} from "./disk-transfer-mode.ts";

describe("disk transfer mode controls", () => {
  it("normalizes absent and unknown values to auto while preserving explicit modes", () => {
    expect(normalizeDiskTransferMode(undefined)).toBe("auto");
    expect(normalizeDiskTransferMode(null)).toBe("auto");
    expect(normalizeDiskTransferMode("")).toBe("auto");
    expect(normalizeDiskTransferMode("udma66")).toBe("auto");
    expect(normalizeDiskTransferMode("dma")).toBe("dma");
    expect(normalizeDiskTransferMode("cd-dma")).toBe("cd-dma");
    expect(normalizeDiskTransferMode("pio")).toBe("pio");
  });

  it("renders all four transfer-mode options and locks when running", () => {
    const html = renderDiskTransferModeControls("dma", false);
    expect(html).toContain('id="setting-disk-transfer-mode"');
    expect(html).toContain('value="dma" selected');
    expect(html).toContain('value="auto"');
    expect(html).toContain('value="cd-dma"');
    expect(html).toContain('value="pio"');

    const locked = renderDiskTransferModeControls("pio", true);
    expect(locked).toContain('id="setting-disk-transfer-mode" disabled');
    expect(locked).toContain('value="pio" selected');
  });
});

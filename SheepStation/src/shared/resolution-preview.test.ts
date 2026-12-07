import { describe, expect, it } from "vitest";
import { resolutionPreview, colourLabel } from "./resolution-preview.ts";
import type { DisplayResizeState } from "./console-resize.ts";
describe("resolution comparison", () => {
  it("uses one scale for both rectangles, retaining aspect ratio and relative size", () => {
    const html = resolutionPreview({ currentWidth: 640, currentHeight: 480, currentBits: 32 } as DisplayResizeState, { width: 1280, height: 960, bits: 16 });
    const sizes = [...html.matchAll(/width:([\d.]+)px;height:([\d.]+)px/g)].map((m) => [Number(m[1]), Number(m[2])]);
    expect(sizes[1][0]).toBeCloseTo(sizes[0][0] * 2);
    expect(sizes[1][1]).toBeCloseTo(sizes[0][1] * 2);
    expect(sizes[0][0] / sizes[0][1]).toBeCloseTo(4 / 3);
    expect(html).toContain("Current: 640 × 480");expect(html).toContain("Selected: 1280 × 960");
    expect(html).toContain("Thousands of colours");
  });
  it("labels actual pixel depths rather than confusing native and Default depth codes", () => {
    expect(colourLabel(8)).toBe("256 colours");expect(colourLabel(32)).toBe("Millions of colours");
  });
});

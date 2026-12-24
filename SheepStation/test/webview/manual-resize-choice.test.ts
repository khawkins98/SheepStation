import { describe, expect, it } from "vitest";
import { manualResizeSize, offeredManualResizeChoice } from "./manual-resize-choice";

describe("registered native manual size control", () => {
  it("preserves the native and Standard defaults", () => {
    expect(manualResizeSize("ati-resize", undefined)).toEqual({ width: 800, height: 600 });
    expect(manualResizeSize("standard-resize", undefined)).toEqual({ width: 1280, height: 720 });
    expect(manualResizeSize("console-interaction", undefined, false)).toEqual({ width: 1280, height: 720 });
    expect(manualResizeSize("console-interaction", undefined, true)).toEqual({ width: 800, height: 600 });
    expect(() => manualResizeSize("standard-resize", "1600x1200")).toThrow("native ATI");
  });
  it.each(["", "1600X1200", "01600x1200", "1600x1200junk", " 1600x1200", "-1600x1200", "319x240", "320x239", "2049x1200"])("refuses malformed or out-of-bounds override %j", (value) => {
    expect(() => manualResizeSize("ati-resize", value)).toThrow();
  });
  it("uses the actual offered row and its bits; unoffered modes cannot be invented", () => {
    const choices = [{ width: 1600, height: 1200, bits: 16 }, { width: 1920, height: 1200, bits: 8 }];
    for (const row of choices) {
      const preferred = manualResizeSize("ati-resize", `${row.width}x${row.height}`);
      expect(offeredManualResizeChoice(choices, preferred)).toEqual({ index: choices.indexOf(row), selected: row });
    }
    expect(() => offeredManualResizeChoice(choices, { width: 1280, height: 720 })).toThrow("not offered");
    expect(() => offeredManualResizeChoice([{ width: 1600, height: 1200, bits: 24 }], choices[0])).toThrow("pixel depth");
  });
});

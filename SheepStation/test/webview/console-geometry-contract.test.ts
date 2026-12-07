import { describe, expect, it } from "vitest";
import { logicalConsoleGeometry, requirePreservedConsoleGeometry, type ConsoleGeometrySnapshot } from "./console-geometry-contract";
const sample = (scale = 1): ConsoleGeometrySnapshot => ({ label: "console-one", scaleBefore: scale, scaleAfter: scale, scaleDuring: scale,
  outer: { width: 900 * scale, height: 800 * scale }, inner: { width: 900 * scale, height: 800 * scale },
  webview: { width: 900, height: 768, devicePixelRatio: scale } });
describe("manual resolution preserves logical Console geometry", () => {
  it("accepts unchanged geometry and both directions of a scale 1/2 transition", () => {
    for (const [from, to] of [[1, 1], [1, 2], [2, 1], [2, 2], [1.25, 1.5]]) {
      expect(requirePreservedConsoleGeometry(sample(from), sample(to)).after.width).toBe(900);
    }
  });
  it("rejects true logical doubling even when all native and CSS fields agree", () => {
    for (const scale of [1, 2]) {
      const enlarged = sample(scale);
      enlarged.outer = { width: 1800 * scale, height: 1600 * scale };
      enlarged.inner = { ...enlarged.outer };
      enlarged.webview = { width: 1800, height: 1568, devicePixelRatio: scale };
      expect(() => requirePreservedConsoleGeometry(sample(), enlarged)).toThrow("changed logical");
    }
  });
  it("rejects growth beyond the one-point rounding allowance", () => {
    const enlarged = sample();
    enlarged.outer.width += 2; enlarged.inner.width += 2; enlarged.webview.width += 2;
    expect(() => requirePreservedConsoleGeometry(sample(), enlarged)).toThrow("changed logical");
  });
  it("refuses an uncorroborated scale rather than concealing CSS growth", () => {
    const torn = sample(2); torn.webview.width = 1800;
    expect(() => requirePreservedConsoleGeometry(sample(), torn)).toThrow("uncertain");
  });
  it.each([0, -1, NaN, Infinity])("refuses invalid scale %s", (scale) => {
    expect(() => logicalConsoleGeometry({ ...sample(), scaleBefore: scale, scaleAfter: scale, scaleDuring: scale })).toThrow("FATAL-HARNESS");
  });
  it("refuses missing or invalid native dimensions and inconsistent viewport height", () => {
    expect(() => logicalConsoleGeometry({ ...sample(), outer: undefined! })).toThrow("FATAL-HARNESS");
    expect(() => logicalConsoleGeometry({ ...sample(), outer: { width: NaN, height: 800 } })).toThrow("uncertain");
    expect(() => logicalConsoleGeometry({ ...sample(), webview: { ...sample().webview, height: 900 } })).toThrow("uncertain");
    const changedChrome = sample(); changedChrome.webview.height -= 32;
    expect(() => requirePreservedConsoleGeometry(sample(), changedChrome)).toThrow("changed logical");
  });
  it("refuses in-snapshot scale changes, DPR disagreement and another window", () => {
    expect(() => logicalConsoleGeometry({ ...sample(), scaleAfter: 2 })).toThrow("uncertain");
    expect(() => logicalConsoleGeometry({ ...sample(), scaleDuring: 2 })).toThrow("uncertain");
    expect(() => logicalConsoleGeometry({ ...sample(), webview: { ...sample().webview, devicePixelRatio: 2 } })).toThrow("uncertain");
    expect(() => requirePreservedConsoleGeometry(sample(), { ...sample(), label: "console-other" })).toThrow("identity");
  });
});

import { afterEach, describe, expect, it, vi } from "vitest";
import { collectSystemIdleSample } from "./console-activity-sample";

afterEach(() => vi.unstubAllGlobals());
describe("read-only system activity observer", () => {
  it("repeatedly samples without creating, appending, removing or style-mutating nodes", () => {
    const forbidden = () => { throw new Error("observer mutated DOM/style"); };
    const style = new Proxy({}, { set: forbidden });
    const svg = { style, remove: forbidden };
    const icon = { style, remove: forbidden, querySelector: () => svg };
    const node = { style, remove: forbidden, appendChild: forbidden, dataset: { activityEvents: "42" },
      classList: { contains: () => false, add: forbidden, remove: forbidden, toggle: forbidden },
      querySelector: (selector: string) => selector.includes("icon") ? icon : { textContent: "Idle" } };
    const root = { style };
    vi.stubGlobal("window", {});
    vi.stubGlobal("document", { documentElement: root, querySelector: () => node, createElement: forbidden,
      body: { append: forbidden, appendChild: forbidden, removeChild: forbidden } });
    let light = true;
    vi.stubGlobal("matchMedia", () => ({ matches: light }));
    vi.stubGlobal("getComputedStyle", (element: unknown) => element === root
      ? { getPropertyValue: (key: string) => key.includes("dim") ? "#626269" : "#185abd" }
      : { color: "rgb(98, 98, 105)" });
    const first = collectSystemIdleSample();
    for (let i = 0; i < 20; i++) {
      expect(collectSystemIdleSample()).toMatchObject({ nodeIdentity: first.nodeIdentity, label: "Idle", events: 42,
        color: "rgb(98, 98, 105)", svgColor: "rgb(98, 98, 105)", themeKey: first.themeKey });
    }
    light = false;
    expect(collectSystemIdleSample().themeKey).not.toBe(first.themeKey);
  });
});

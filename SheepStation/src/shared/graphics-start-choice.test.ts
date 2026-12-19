import { describe, expect, it } from "vitest";
import { asksForGraphics, currentGraphicsAdapter, renderGraphicsStartChoice } from "./graphics-start-choice.ts";

describe("fresh-start graphics choice", () => {
  it("asks older and new NewWorld profiles until explicitly remembered", () => {
    expect(asksForGraphics({ machine_target: "newworld" })).toBe(true);
    expect(asksForGraphics({ machine_target: "newworld", graphics_choice_remembered: false })).toBe(true);
    expect(asksForGraphics({ machine_target: "newworld", graphics_choice_remembered: true })).toBe(false);
    expect(asksForGraphics({ machine_target: "oldworld" })).toBe(false);
    expect(asksForGraphics({ machine_target: "newworld", hosted_opengl: true })).toBe(false);
  });
  it("preselects the actual adapter and preserves an existing experimental choice", () => {
    expect(currentGraphicsAdapter({ ati_graphics: false })).toBe("default");
    expect(currentGraphicsAdapter({ ati_graphics: true })).toBe("rage128");
    expect(currentGraphicsAdapter({ ati_graphics: true, r100_graphics: true })).toBe("r100");
    expect(renderGraphicsStartChoice("r100")).toContain('value="r100" checked');
    expect(renderGraphicsStartChoice("default")).not.toContain('value="r100"');
    expect(renderGraphicsStartChoice("rage128")).toContain('value="rage128" checked');
  });
});

import { describe, expect, it } from "vitest";
import {
  parseStoredConsoleWindowState,
  logicalConsoleFrame,
  planConsoleWindowRestore,
  type ConsoleMonitorFrame,
} from "./console-window-state.ts";

const minimum = { width: 680, height: 520 };
const primary: ConsoleMonitorFrame = {
  workArea: { x: 0, y: 24, width: 1728, height: 1088 },
};
const secondary: ConsoleMonitorFrame = {
  workArea: { x: 1728, y: 0, width: 2560, height: 1440 },
};

describe("planConsoleWindowRestore", () => {
  it("preserves a fully valid frame on the display with the largest real intersection", () => {
    expect(planConsoleWindowRestore(
      { x: 1900, y: 100, width: 920, height: 700 },
      [primary, secondary], primary, minimum,
    )).toEqual({
      x: 1900, y: 100, width: 920, height: 700, usedFallbackMonitor: false,
    });
  });

  it("centers a secondary-display frame on the primary after that display is removed", () => {
    const result = planConsoleWindowRestore(
      { x: 2200, y: 120, width: 920, height: 700 },
      [primary], primary, minimum,
    );
    expect(result).toEqual({
      x: 404, y: 218, width: 920, height: 700, usedFallbackMonitor: true,
    });
  });

  it("shrinks and clamps a saved frame when the display resolution decreases", () => {
    const smaller = { workArea: { x: 0, y: 24, width: 1280, height: 696 } };
    expect(planConsoleWindowRestore(
      { x: 400, y: 200, width: 1600, height: 1000 },
      [smaller], smaller, minimum,
    )).toEqual({
      x: 0, y: 24, width: 1280, height: 696, usedFallbackMonitor: false,
    });
  });

  it("applies logical minimums without exceeding the logical work area", () => {
    const retina = { workArea: { x: 0, y: 24, width: 750, height: 500 } };
    expect(planConsoleWindowRestore(
      { x: 50, y: 50, width: 250, height: 200 },
      [retina], retina, minimum,
    )).toEqual({
      x: 50, y: 24, width: 680, height: 500, usedFallbackMonitor: false,
    });
  });

  it("uses one logical axis across Retina-primary and standard-secondary displays", () => {
    // Tauri may report these same work areas as physical x=0/3456 at scale 2
    // and x=1728 at scale 1. The adapter normalizes each by its own scale
    // before this policy sees them, so a secondary frame cannot be mistaken
    // for a primary-frame overlap.
    const retinaPrimary = { workArea: logicalConsoleFrame(
      { x: 0, y: 48, width: 3456, height: 2176 }, 2,
    ) };
    const standardLeft = { workArea: logicalConsoleFrame(
      { x: -1920, y: 0, width: 1920, height: 1080 }, 1,
    ) };
    const saved = logicalConsoleFrame(
      { x: -1800, y: 100, width: 920, height: 700 }, 1,
    );
    expect(planConsoleWindowRestore(
      saved,
      [retinaPrimary, standardLeft], retinaPrimary, minimum,
    )).toEqual({
      x: -1800, y: 100, width: 920, height: 700, usedFallbackMonitor: false,
    });
  });

  it("refuses a nonsensical scale instead of manufacturing coordinates", () => {
    expect(() => logicalConsoleFrame(
      { x: 0, y: 0, width: 920, height: 700 }, 0,
    )).toThrow(RangeError);
  });

  it("fails safe when a topology race reports no monitors", () => {
    expect(planConsoleWindowRestore(
      { x: 100, y: 100, width: 920, height: 700 }, [], null, minimum,
    )).toBeNull();
  });
});

describe("parseStoredConsoleWindowState", () => {
  it("accepts the logical-coordinate v2 state", () => {
    const state = { version: 2, x: -1800, y: 100, width: 920, height: 700, fullscreen: true };
    expect(parseStoredConsoleWindowState(JSON.stringify(state))).toEqual(state);
  });

  it("refuses v1 physical coordinates because their source monitor scale is unknowable", () => {
    expect(parseStoredConsoleWindowState(JSON.stringify({
      version: 1, x: 3456, y: 200, width: 1840, height: 1400, fullscreen: false,
    }))).toBeNull();
  });
});

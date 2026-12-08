import { describe, expect, it } from "vitest";
import {
  CPU_CLOCK_MAX_MHZ,
  CPU_CLOCK_MIN_MHZ,
  DEFAULT_CPU_CLOCK_MHZ,
  cpuClockView,
  normalizeCpuClockMhz,
  renderCpuClockControls,
} from "./cpu-clock.ts";

describe("cpu-clock settings", () => {
  it("normalizes and clamps manual MHz values into the emulator range", () => {
    expect(normalizeCpuClockMhz("733")).toBe(733);
    expect(normalizeCpuClockMhz("50")).toBe(CPU_CLOCK_MIN_MHZ);
    expect(normalizeCpuClockMhz("4500")).toBe(CPU_CLOCK_MAX_MHZ);
    expect(normalizeCpuClockMhz("866.6")).toBe(867);
    expect(normalizeCpuClockMhz("")).toBe(DEFAULT_CPU_CLOCK_MHZ);
    expect(normalizeCpuClockMhz("0")).toBe(DEFAULT_CPU_CLOCK_MHZ);
    expect(normalizeCpuClockMhz("not-a-number")).toBe(DEFAULT_CPU_CLOCK_MHZ);
  });

  it("maps absent, zero, preset, and custom prefs cleanly", () => {
    expect(cpuClockView(undefined)).toEqual({ presetValue: "", isCustom: false, customMhz: 900 });
    expect(cpuClockView("")).toEqual({ presetValue: "", isCustom: false, customMhz: 900 });
    expect(cpuClockView("0")).toEqual({ presetValue: "", isCustom: false, customMhz: 900 });
    expect(cpuClockView("400")).toEqual({ presetValue: "400", isCustom: false, customMhz: 400 });
    expect(cpuClockView("100")).toEqual({ presetValue: "100", isCustom: false, customMhz: 100 });
    expect(cpuClockView("733")).toEqual({ presetValue: "custom", isCustom: true, customMhz: 733 });
    expect(cpuClockView("900")).toEqual({ presetValue: "custom", isCustom: true, customMhz: 900 });
  });

  it("renders hidden custom input for defaults/presets and visible custom input for explicit values", () => {
    const defHtml = renderCpuClockControls(undefined, false);
    expect(defHtml).toContain('id="setting-cpuclock-preset"');
    expect(defHtml).toContain('option value="" selected>Default (900 MHz)');
    expect(defHtml).toContain('id="custom-cpuclock-group" style="display:none"');

    const customHtml = renderCpuClockControls("733", false);
    expect(customHtml).toContain('option value="custom" selected>Custom…');
    expect(customHtml).toContain('id="custom-cpuclock-group" style=""');
    expect(customHtml).toContain('id="setting-cpuclock-mhz" value="733"');

    const lockedHtml = renderCpuClockControls("400", true);
    expect(lockedHtml).toMatch(/id="setting-cpuclock-preset"[^>]*disabled/);
    expect(lockedHtml).toMatch(/id="setting-cpuclock-mhz"[^>]*disabled/);
  });
});

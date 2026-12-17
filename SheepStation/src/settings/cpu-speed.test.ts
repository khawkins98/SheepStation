import { beforeAll, describe, expect, it, vi } from "vitest";
import {
  CPU_SPEED_DEFAULT_PCT,
  CPU_SPEED_MAX_PCT,
  CPU_SPEED_MIN_PCT,
  cpuSpeedLabel,
  normalizeCpuSpeedPct,
  renderCpuSpeedControls,
} from "./cpu-speed.ts";
import { runningAvailability } from "./live-while-running.ts";

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

describe("CPU speed limit settings", () => {
  it("normalizes values into [1, 100] with 100% default", () => {
    expect(normalizeCpuSpeedPct(undefined)).toBe(CPU_SPEED_DEFAULT_PCT);
    expect(normalizeCpuSpeedPct("")).toBe(CPU_SPEED_DEFAULT_PCT);
    expect(normalizeCpuSpeedPct("abc")).toBe(CPU_SPEED_DEFAULT_PCT);
    expect(normalizeCpuSpeedPct(0)).toBe(CPU_SPEED_MIN_PCT);
    expect(normalizeCpuSpeedPct(-10)).toBe(CPU_SPEED_MIN_PCT);
    expect(normalizeCpuSpeedPct(1)).toBe(1);
    expect(normalizeCpuSpeedPct(25.4)).toBe(25);
    expect(normalizeCpuSpeedPct(150)).toBe(CPU_SPEED_MAX_PCT);
    expect(cpuSpeedLabel(100)).toBe("100% (Unlimited)");
    expect(cpuSpeedLabel(25)).toBe("25%");
  });

  it("renders an always-live slider and presets with Mac wording and no em dashes", () => {
    const html = renderCpuSpeedControls("25");
    expect(html).toContain('id="setting-cpuspeed"');
    expect(html).toContain('min="1" max="100"');
    expect(html).toContain('value="25"');
    expect(html).toContain("25%");
    expect(html).toContain('data-action="cpuspeed-preset"');
    expect(html).not.toContain("disabled");
    expect(html).not.toMatch(/\bVMs?\b/);
    expect(html).not.toContain("—");
  });

  it("keeps advanced section partly-live while running", () => {
    expect(runningAvailability("advanced")).toBe("partly-live");
  });
});

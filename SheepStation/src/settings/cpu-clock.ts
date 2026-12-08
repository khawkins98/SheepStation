/** Reported PowerPC CPU clock speed (`cpuclock` pref in MHz).
 *  Absent or `0` defers to the emulator default (900 MHz); explicit values are
 *  clamped to [100, 2000] MHz so signed 32-bit Hz Gestalt('pclk') values never wrap. */
import { escapeAttr } from "../shared/escape.ts";

export const DEFAULT_CPU_CLOCK_MHZ = 900;
export const CPU_CLOCK_MIN_MHZ = 100;
export const CPU_CLOCK_MAX_MHZ = 2000;

export const CPU_CLOCK_PRESETS: ReadonlyArray<readonly [string, string]> = [
  ["", `Default (${DEFAULT_CPU_CLOCK_MHZ} MHz)`],
  ["500", "500 MHz (Power Mac G4)"],
  ["400", "400 MHz (Power Mac G4 Sawtooth)"],
  ["100", "100 MHz (Legacy default)"],
];

const PRESET_VALUES = new Set(CPU_CLOCK_PRESETS.map(([value]) => value));

export interface CpuClockView {
  readonly presetValue: string;
  readonly isCustom: boolean;
  readonly customMhz: number;
}

export function normalizeCpuClockMhz(value: string | number): number {
  const parsed = Number(value);
  if (!Number.isFinite(parsed) || parsed <= 0) return DEFAULT_CPU_CLOCK_MHZ;
  return Math.min(CPU_CLOCK_MAX_MHZ, Math.max(CPU_CLOCK_MIN_MHZ, Math.round(parsed)));
}

export function cpuClockView(rawPref: string | undefined): CpuClockView {
  const trimmed = (rawPref ?? "").trim();
  if (!trimmed || trimmed === "0") {
    return { presetValue: "", isCustom: false, customMhz: DEFAULT_CPU_CLOCK_MHZ };
  }
  const normalized = String(normalizeCpuClockMhz(trimmed));
  if (PRESET_VALUES.has(normalized)) {
    return { presetValue: normalized, isCustom: false, customMhz: Number(normalized) };
  }
  return { presetValue: "custom", isCustom: true, customMhz: Number(normalized) };
}

export function renderCpuClockControls(rawPref: string | undefined, isRunning: boolean): string {
  const view = cpuClockView(rawPref);
  const disabled = isRunning ? "disabled" : "";
  return `
      <div class="form-group">
        <label for="setting-cpuclock-preset">Reported CPU Speed</label>
        <select class="input" id="setting-cpuclock-preset" ${disabled}>
          ${CPU_CLOCK_PRESETS.map(([value, label]) =>
            `<option value="${escapeAttr(value)}" ${view.presetValue === value ? "selected" : ""}>${label}</option>`,
          ).join("")}
          <option value="custom" ${view.isCustom ? "selected" : ""}>Custom…</option>
        </select>
        <p class="ss-text-muted">Sets the PowerPC clock speed reported to Mac OS and apps such as QuickTime (100–2000 MHz). Does not throttle or overclock the JIT; bus clock stays 100 MHz and timebase stays 25 MHz. Takes effect on the next start.</p>
      </div>
      <div class="form-group" id="custom-cpuclock-group" style="${view.isCustom ? "" : "display:none"}">
        <label for="setting-cpuclock-mhz">Custom CPU Speed (MHz)</label>
        <div class="settings-actions" style="display: flex; gap: 8px; align-items: center; flex-wrap: wrap;">
          <input type="number" class="input" id="setting-cpuclock-mhz" value="${escapeAttr(String(view.customMhz))}" min="${CPU_CLOCK_MIN_MHZ}" max="${CPU_CLOCK_MAX_MHZ}" step="1" style="width: 110px;" ${disabled} />
          <span class="ss-text-muted">MHz (${CPU_CLOCK_MIN_MHZ}–${CPU_CLOCK_MAX_MHZ})</span>
        </div>
      </div>`;
}

/** Live CPU speed limit (`cpuspeed` pref, 1..100%, default 100 unlimited). */
import { escapeAttr, escapeHtml } from "../shared/escape.ts";

export const CPU_SPEED_DEFAULT_PCT = 100;
export const CPU_SPEED_MIN_PCT = 1;
export const CPU_SPEED_MAX_PCT = 100;

export const CPU_SPEED_PRESETS: ReadonlyArray<readonly [number, string]> = [
  [100, "100% (Unlimited)"],
  [50, "50%"],
  [25, "25%"],
  [10, "10%"],
];

export function normalizeCpuSpeedPct(value: string | number | undefined): number {
  if (typeof value === "string" && value.trim() === "") return CPU_SPEED_DEFAULT_PCT;
  const parsed = Number(value);
  if (!Number.isFinite(parsed)) return CPU_SPEED_DEFAULT_PCT;
  return Math.min(CPU_SPEED_MAX_PCT, Math.max(CPU_SPEED_MIN_PCT, Math.round(parsed)));
}

export function cpuSpeedLabel(percent: number): string {
  const pct = normalizeCpuSpeedPct(percent);
  return pct === CPU_SPEED_DEFAULT_PCT ? "100% (Unlimited)" : `${pct}%`;
}

export function renderCpuSpeedControls(rawPref: string | undefined): string {
  const pct = normalizeCpuSpeedPct(rawPref);
  const presets = CPU_SPEED_PRESETS.map(([preset, label]) => {
    const active = pct === preset;
    return `<button type="button" class="btn btn-secondary btn-sm${active ? " is-active" : ""}" data-action="cpuspeed-preset" data-cpuspeed="${preset}" aria-pressed="${active ? "true" : "false"}">${escapeHtml(label)}</button>`;
  }).join("");

  return `
      <div class="form-group">
        <div style="display: flex; justify-content: space-between; align-items: baseline; gap: 12px;">
          <label for="setting-cpuspeed">CPU Speed Limit</label>
          <strong id="cpuspeed-value-label">${escapeHtml(cpuSpeedLabel(pct))}</strong>
        </div>
        <input type="range" class="input" id="setting-cpuspeed" min="${CPU_SPEED_MIN_PCT}" max="${CPU_SPEED_MAX_PCT}" step="1" value="${escapeAttr(String(pct))}" />
        <div class="settings-actions" style="display: flex; gap: 8px; align-items: center; flex-wrap: wrap; margin-top: 8px;">
          ${presets}
        </div>
        <p class="ss-text-muted">Limits how much host CPU time this Mac uses (1% to 100%). Timebase, timers, and Mac OS clocks keep running at normal speed. Changes apply immediately while this Mac is running.</p>
      </div>`;
}

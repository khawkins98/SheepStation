import { escapeHtml } from "../shared/escape.ts";
import { formatSdl3CpuLabel } from "../shared/sdl3-console.ts";

/**
 * The emulator reports its whole process's CPU time over wall time (`ns_sample_process_cpu_percent`
 * in rpc_server.cpp), so every thread counts and the total is not capped at one core.
 */
export const CPU_USAGE_HELP =
  "Shows how much of your computer's processor this Mac is using. 100% means one full processor core, "
  + "as in Activity Monitor. Mac OS runs on one core, while the display and sound can use others, "
  + "so a reading above 100% is normal when this Mac is busy.";

export function renderCpuUsage(cpuPct: number | null | undefined): string {
  // The stats poll rewrites the text of [data-sdl3-cpu]; the button stays outside it to survive.
  return `<div class="cpu-usage">
          <span data-sdl3-cpu>${escapeHtml(formatSdl3CpuLabel(cpuPct))}</span>
          <span class="cpu-usage__help">
            <button type="button" class="cpu-usage__info" aria-label="About CPU usage" aria-describedby="cpu-usage-help"><svg viewBox="0 0 16 16" width="14" height="14" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" aria-hidden="true"><circle cx="8" cy="8" r="6.3"/><path d="M8 7.4v3.6M8 4.9v.1"/></svg></button>
            <span class="cpu-usage__tip" id="cpu-usage-help" role="tooltip">${escapeHtml(CPU_USAGE_HELP)}</span>
          </span>
        </div>`;
}

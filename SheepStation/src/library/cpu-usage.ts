import { escapeHtml } from "../shared/escape.ts";
import { formatSdl3CpuLabel } from "../shared/sdl3-console.ts";

/**
 * The emulator reports its whole process's CPU time over wall time (`ns_sample_process_cpu_percent`
 * in rpc_server.cpp), so every thread counts and the total is not capped at one core.
 */
export const CPU_USAGE_HELP =
  "100% means one full processor core, as in Activity Monitor. A reading above 100% is normal when "
  + "this Mac is busy, because display and sound can use other cores.";

/** Kept outside the DOM so a dismissed tip stays closed when the library re-renders under it. */
let dismissed = false;

/** Escape closes the tip without moving pointer or focus; it can reopen once both have left. */
export function bindCpuUsageHelp(doc: Document): void {
  const help = () => doc.querySelector<HTMLElement>(".cpu-usage__help");
  const inUse = (el: HTMLElement) => el.matches(":hover, :focus-within");
  doc.addEventListener("keydown", (event) => {
    const el = help();
    if (event.key !== "Escape" || event.isComposing || dismissed || !el || !inUse(el)) return;
    event.preventDefault();
    dismissed = true;
    el.classList.add("is-dismissed");
  });
  const rearm = () => {
    const el = help();
    if (!dismissed || (el && inUse(el))) return;
    dismissed = false;
    el?.classList.remove("is-dismissed");
  };
  doc.addEventListener("pointerover", rearm);
  doc.addEventListener("focusin", rearm);
}

export function renderCpuUsage(cpuPct: number | null | undefined): string {
  // The stats poll rewrites the text of [data-sdl3-cpu]; the button stays outside it to survive.
  // The full render replaces everything and restores focus by id, so the button needs one.
  return `<div class="cpu-usage">
          <span data-sdl3-cpu>${escapeHtml(formatSdl3CpuLabel(cpuPct))}</span>
          <span class="cpu-usage__help${dismissed ? " is-dismissed" : ""}">
            <button type="button" id="cpu-usage-info" class="cpu-usage__info" aria-label="About CPU usage" aria-describedby="cpu-usage-help"><svg viewBox="0 0 16 16" width="14" height="14" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" aria-hidden="true"><circle cx="8" cy="8" r="6.3"/><path d="M8 7.4v3.6M8 4.9v.1"/></svg></button>
            <span class="cpu-usage__tip" id="cpu-usage-help" role="tooltip">${escapeHtml(CPU_USAGE_HELP)}</span>
          </span>
        </div>`;
}

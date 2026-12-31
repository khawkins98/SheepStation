import { describe, expect, it, vi } from "vitest";
import libraryViewTs from "./library-view.ts?raw";
import stylesCss from "../styles.css?raw";
import { escapeHtml } from "../shared/escape.ts";
import mainTs from "../main.ts?raw";
import { bindCpuUsageHelp, CPU_USAGE_HELP, renderCpuUsage } from "./cpu-usage.ts";

describe("running Mac CPU usage", () => {
  it("keeps the polled value separate from the info button", () => {
    // The stats poll replaces the text of [data-sdl3-cpu], so the button must not be inside it.
    expect(renderCpuUsage(111)).toContain("<span data-sdl3-cpu>CPU 111%</span>");
    expect(renderCpuUsage(undefined)).toContain("<span data-sdl3-cpu>CPU --%</span>");
  });

  it("offers the explanation to pointer, keyboard and screen reader users", () => {
    const html = renderCpuUsage(111);
    expect(html).toMatch(/<button type="button"[^>]*aria-label="About CPU usage"[^>]*aria-describedby="cpu-usage-help"/);
    expect(html).toContain(`<span class="cpu-usage__tip" id="cpu-usage-help" role="tooltip">${escapeHtml(CPU_USAGE_HELP)}</span>`);
    expect(stylesCss).toMatch(/\n\.cpu-usage__tip \{[^}]*visibility: hidden;[^}]*\}/);
    expect(stylesCss).toMatch(/\.cpu-usage__help:not\(\.is-dismissed\):hover \.cpu-usage__tip,\n\.cpu-usage__help:not\(\.is-dismissed\):focus-within \.cpu-usage__tip \{ visibility: visible; \}/);
  });

  it("has the id that render() uses to restore focus after replacing the library", () => {
    expect(renderCpuUsage(111)).toContain('id="cpu-usage-info"');
    expect(mainTs).toContain("restore = document.getElementById(activeId)");
  });

  it("stays closed after Escape, across re-renders, until pointer and focus have left", () => {
    expect(mainTs).toContain("bindCpuUsageHelp(document)");
    let inUse = true;
    const classList = { add: vi.fn(), remove: vi.fn() };
    const listeners = new Map<string, (event: unknown) => void>();
    bindCpuUsageHelp({
      querySelector: () => ({ matches: () => inUse, classList }),
      addEventListener: (type: string, fn: (event: unknown) => void) => listeners.set(type, fn),
    } as unknown as Document);
    const preventDefault = vi.fn();
    const escape = () => listeners.get("keydown")!({ key: "Escape", preventDefault });

    escape();
    expect(classList.add).toHaveBeenCalledWith("is-dismissed");
    listeners.get("focusin")!({});
    expect(renderCpuUsage(111)).toContain("cpu-usage__help is-dismissed");

    inUse = false;
    listeners.get("pointerover")!({});
    expect(classList.remove).toHaveBeenCalledWith("is-dismissed");
    expect(renderCpuUsage(111)).not.toContain("is-dismissed");
    escape(); // Escape belongs to someone else while the tip is closed.
    expect(preventDefault).toHaveBeenCalledTimes(1);
  });

  it("says what 100% means and why the value can exceed it", () => {
    expect(CPU_USAGE_HELP).toContain("100% means one full processor core");
    expect(CPU_USAGE_HELP).toContain("above 100%");
  });

  it("is what the running panel renders", () => {
    expect(libraryViewTs).toContain("${renderCpuUsage(store.sdl3CpuPctByVm.get(vm.id))}");
  });
});

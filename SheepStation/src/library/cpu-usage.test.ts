import { describe, expect, it } from "vitest";
import libraryViewTs from "./library-view.ts?raw";
import stylesCss from "../styles.css?raw";
import { escapeHtml } from "../shared/escape.ts";
import { CPU_USAGE_HELP, renderCpuUsage } from "./cpu-usage.ts";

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
    expect(stylesCss).toContain(".cpu-usage__help:hover .cpu-usage__tip");
    expect(stylesCss).toContain(".cpu-usage__help:focus-within .cpu-usage__tip");
  });

  it("says what 100% means and why the value can exceed it", () => {
    expect(CPU_USAGE_HELP).toContain("100% means one full processor core");
    expect(CPU_USAGE_HELP).toContain("above 100%");
  });

  it("is what the running panel renders", () => {
    expect(libraryViewTs).toContain("${renderCpuUsage(store.sdl3CpuPctByVm.get(vm.id))}");
  });
});

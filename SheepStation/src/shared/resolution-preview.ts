import type { DisplayResizeChoice, DisplayResizeState } from "./console-resize.ts";

export const colourLabel = (bits: number | undefined) => bits === 32 ? "Millions of colours"
  : bits === 16 ? "Thousands of colours" : bits ? `${2 ** bits} colours` : "Current colour depth";

/** Both rectangles share one scale: aspect ratio and relative area are visible. */
export function resolutionPreview(plan: DisplayResizeState, selected: DisplayResizeChoice): string {
  const scale = Math.min(180 / Math.max(plan.currentWidth, selected.width), 112 / Math.max(plan.currentHeight, selected.height));
  const box = (w: number, h: number, label: string, bits: number | undefined) => `<div class="resolution-preview__item">
    <div class="resolution-preview__stage" aria-hidden="true"><div class="resolution-preview__screen" style="width:${w * scale}px;height:${h * scale}px"></div></div>
    <strong>${label}: ${w} × ${h}</strong><span>${colourLabel(bits)}</span></div>`;
  return box(plan.currentWidth, plan.currentHeight, "Current", plan.currentBits)
    + '<span class="resolution-preview__arrow" aria-hidden="true">→</span>'
    + box(selected.width, selected.height, "Selected", selected.bits);
}

/** Match the limits shown in Configuration and QuickDraw's 14-bit rowBytes. */
function dimension(value: string | number, min: number, max: number, fallback: number): number {
  const parsed = Number(value);
  return Number.isFinite(parsed) && parsed > 0
    ? Math.min(max, Math.max(min, Math.round(parsed)))
    : fallback;
}

export function customScreenPreference(width: string | number, height: string | number): string {
  return `win/${dimension(width, 320, 4095, 800)}/${dimension(height, 240, 3000, 600)}`;
}

type ResolutionInput = Pick<HTMLInputElement, "value" | "dispatchEvent">;

export function bindMatchDeviceDisplay(
  button: EventTarget,
  widthInput: ResolutionInput,
  heightInput: ResolutionInput,
  display: Pick<Screen, "width" | "height">,
): void {
  button.addEventListener("click", () => {
    const [, width, height] = customScreenPreference(display.width, display.height).split("/");
    widthInput.value = width;
    heightInput.value = height;
    // The configuration save handler reads both fields. Emit only once after
    // filling both, so a second concurrent save cannot overwrite the geometry.
    // At 32 bpp each pixel already occupies four bytes; rounding pixel width
    // to a multiple of four would needlessly change a 1470-point display.
    widthInput.dispatchEvent(new Event("change"));
  });
}

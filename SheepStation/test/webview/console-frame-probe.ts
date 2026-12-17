/**
 * Transport-independent guest framebuffer pixel probes (#3815).
 *
 * Under noVNC, WebDriver specs read pixels from `.console-display__rfb canvas`.
 * Under Native SDL3 Console (`NS_CONSOLE_TRANSPORT=sdl3`), no Console WebView exists;
 * `capture_vm_console_screenshot` returns an authenticated `METHOD_CONSOLE_FRAME = 46`
 * SHM PNG snapshot from `SheepShaver`. Keeping the RGBA math and SHM PNG decoder here
 * lets specs validate guest frames identically across both transports.
 */

export interface GuestFramePixelSample {
  width: number;
  height: number;
  rgba: number[];
  cropWidth?: number;
  cropHeight?: number;
  pngBase64?: string;
}

export interface GuestPixelDiversity {
  hasPixels: boolean;
  darkest: number;
  brightest: number;
  distinctColors: number;
}

export interface ColorDominance {
  blue: number;
  red: number;
}

/** Measure luminance span and coarse RGB bucket diversity over an RGBA byte buffer. */
export function inspectRgbaDiversity(rgba: ArrayLike<number>): GuestPixelDiversity {
  if (rgba.length < 4) {
    return { hasPixels: false, darkest: 255, brightest: 0, distinctColors: 0 };
  }
  const stride = Math.max(4, Math.floor(rgba.length / 20_000 / 4) * 4);
  let darkest = 255;
  let brightest = 0;
  const colors = new Set<number>();
  for (let offset = 0; offset + 2 < rgba.length; offset += stride) {
    const red = rgba[offset];
    const green = rgba[offset + 1];
    const blue = rgba[offset + 2];
    const luminance = Math.round((red + green + blue) / 3);
    darkest = Math.min(darkest, luminance);
    brightest = Math.max(brightest, luminance);
    colors.add(((red >> 5) << 6) | ((green >> 5) << 3) | (blue >> 5));
  }
  return {
    hasPixels: darkest < 80 && brightest > 210 && colors.size >= 8,
    darkest,
    brightest,
    distinctColors: colors.size,
  };
}

/** Count pixels strongly skewed toward blue vs red to detect BGRA/RGBA channel reversal. */
export function rgbaColorDominance(rgba: ArrayLike<number>): ColorDominance {
  let blue = 0;
  let red = 0;
  for (let offset = 0; offset + 2 < rgba.length; offset += 16) {
    const delta = rgba[offset + 2] - rgba[offset];
    if (delta > 40) blue += 1;
    if (delta < -40) red += 1;
  }
  return { blue, red };
}

/** Compute FNV-1a 32-bit hex digest over RGB components of an RGBA buffer. */
export function rgbaSignatureHex(rgba: ArrayLike<number>): string {
  if (rgba.length < 4) return "";
  let hash = 2166136261;
  for (let offset = 0; offset + 2 < rgba.length; offset += 4) {
    hash ^= rgba[offset] | (rgba[offset + 1] << 8) | (rgba[offset + 2] << 16);
    hash = Math.imul(hash, 16777619);
  }
  return (hash >>> 0).toString(16).padStart(8, "0");
}

/** Fraction of sampled pixels whose combined RGB delta exceeds `threshold` (default 75). */
export function rgbaSampleDifference(
  before: ArrayLike<number>,
  after: ArrayLike<number>,
  threshold = 75,
): number {
  if (before.length === 0 || before.length !== after.length) return 0;
  let changed = 0;
  for (let offset = 0; offset + 2 < before.length; offset += 4) {
    const delta =
      Math.abs(before[offset] - after[offset]) +
      Math.abs(before[offset + 1] - after[offset + 1]) +
      Math.abs(before[offset + 2] - after[offset + 2]);
    if (delta > threshold) changed += 1;
  }
  return changed / (before.length / 4);
}

/**
 * Fraction of pixels changed between `baseline` and `created` that returned
 * within `threshold` of `baseline` in `cleaned`.
 */
export function rgbaSampleRestoration(
  baseline: ArrayLike<number>,
  created: ArrayLike<number>,
  cleaned: ArrayLike<number>,
  threshold = 75,
): number {
  if (
    baseline.length === 0 ||
    baseline.length !== created.length ||
    baseline.length !== cleaned.length
  ) {
    return 0;
  }
  let createdPixels = 0;
  let restoredPixels = 0;
  for (let offset = 0; offset + 2 < baseline.length; offset += 4) {
    const createDelta =
      Math.abs(baseline[offset] - created[offset]) +
      Math.abs(baseline[offset + 1] - created[offset + 1]) +
      Math.abs(baseline[offset + 2] - created[offset + 2]);
    if (createDelta <= threshold) continue;
    createdPixels += 1;
    const cleanupDelta =
      Math.abs(baseline[offset] - cleaned[offset]) +
      Math.abs(baseline[offset + 1] - cleaned[offset + 1]) +
      Math.abs(baseline[offset + 2] - cleaned[offset + 2]);
    if (cleanupDelta <= threshold) restoredPixels += 1;
  }
  return createdPixels === 0 ? 0 : restoredPixels / createdPixels;
}

/**
 * Root-mean-square RGB distance between two equal-sized RGBA region buffers.
 * Returns NaN on empty or mismatched buffers so both growth and shrink waits fail closed.
 */
export function rgbaRegionRms(left: ArrayLike<number>, right: ArrayLike<number>): number {
  if (left.length === 0 || left.length !== right.length) return Number.NaN;
  let squared = 0;
  let channels = 0;
  for (let index = 0; index + 2 < left.length; index += 4) {
    for (let component = 0; component < 3; component += 1) {
      const delta = left[index + component] - right[index + component];
      squared += delta * delta;
      channels += 1;
    }
  }
  return channels === 0 ? Number.NaN : Math.sqrt(squared / channels);
}

/**
 * Capture a live SDL3 guest framebuffer snapshot via `capture_vm_console_screenshot`
 * (`METHOD_CONSOLE_FRAME = 46` SHM) and decode it inside the active WebView.
 *
 * When `targetWidth` and `targetHeight` are provided (e.g., `160, 120`), downsamples to
 * that grid; otherwise returns full intrinsic resolution or a `cropBox` in 640x480
 * guest coordinates.
 */
async function captureSdl3FramePixelsOnce(
  vmId: string,
  options: {
    targetWidth?: number;
    targetHeight?: number;
    cropBox640?: [number, number, number, number];
    includePng?: boolean;
  } = {},
): Promise<GuestFramePixelSample> {
  const { browser } = await import("@wdio/globals");
  return browser.executeAsync<
    GuestFramePixelSample | (Omit<GuestFramePixelSample, "rgba"> & { packed: string }) | { error: string },
    [string, { targetWidth?: number; targetHeight?: number; cropBox640?: [number, number, number, number]; includePng?: boolean }]
  >(
    (
      id,
      opts,
      done,
    ) => {
      const tauri = (
        window as unknown as {
          __TAURI_INTERNALS__?: {
            invoke: (command: string, args: object) => Promise<unknown>;
          };
        }
      ).__TAURI_INTERNALS__;
      if (!tauri) {
        done({ error: "missing __TAURI_INTERNALS__" });
        return;
      }
      tauri
        .invoke("capture_vm_console_screenshot", { id })
        .then((src) => {
          if (typeof src !== "string" || !src.startsWith("data:image/png;base64,")) {
            done({ error: `unexpected screenshot payload: ${String(src).slice(0, 64)}` });
            return;
          }
          const fullPngBase64 = src.slice("data:image/png;base64,".length);
          const img = new Image();
          img.onload = () => {
            const intrinsicW = img.naturalWidth;
            const intrinsicH = img.naturalHeight;
            if (intrinsicW <= 0 || intrinsicH <= 0) {
              done({ width: 0, height: 0, rgba: [] });
              return;
            }
            const canvas = document.createElement("canvas");
            const ctx = canvas.getContext("2d", { willReadFrequently: true });
            if (!ctx) {
              done({ error: "2d canvas context unavailable" });
              return;
            }
            if (opts.cropBox640) {
              const [left640, top640, right640, bottom640] = opts.cropBox640;
              const sx = Math.round((left640 * intrinsicW) / 640);
              const sy = Math.round((top640 * intrinsicH) / 480);
              const sw = Math.max(1, Math.round(((right640 - left640) * intrinsicW) / 640));
              const sh = Math.max(1, Math.round(((bottom640 - top640) * intrinsicH) / 480));
              canvas.width = sw;
              canvas.height = sh;
              ctx.drawImage(img, sx, sy, sw, sh, 0, 0, sw, sh);
              // A numeric array makes WebDriver serialize every channel separately.
              // Preserve all RGBA bytes and bound the argument count for wide crops.
              const bytes = ctx.getImageData(0, 0, sw, sh).data;
              let binary = "";
              for (let i = 0; i < bytes.length; i += 8192) {
                binary += String.fromCharCode(...bytes.subarray(i, i + 8192));
              }
              done({
                width: intrinsicW,
                height: intrinsicH,
                cropWidth: sw,
                cropHeight: sh,
                packed: btoa(binary),
                ...(opts.includePng ? { pngBase64: canvas.toDataURL("image/png").split(",")[1] } : {}),
              });
              return;
            }
            const outW = opts.targetWidth ?? intrinsicW;
            const outH = opts.targetHeight ?? intrinsicH;
            canvas.width = outW;
            canvas.height = outH;
            ctx.drawImage(img, 0, 0, outW, outH);
            done({
              width: intrinsicW,
              height: intrinsicH,
              rgba: Array.from(ctx.getImageData(0, 0, outW, outH).data),
              ...(opts.includePng ? { pngBase64: fullPngBase64 } : {}),
            });
          };
          img.onerror = () => done({ error: "failed to decode screenshot PNG" });
          img.src = src;
        })
        .catch((err) => done({ error: String(err) }));
    },
    vmId,
    options,
  ).then((result) => {
    if ("error" in result) {
      throw new Error(`captureSdl3FramePixels(${vmId}): ${result.error}`);
    }
    if ("packed" in result) {
      const { packed, ...sample } = result;
      const bytes = Buffer.from(packed, "base64");
      if (bytes.length !== (sample.cropWidth ?? 0) * (sample.cropHeight ?? 0) * 4) {
        throw new Error("Incomplete Console crop");
      }
      return { ...sample, rgba: Array.from(bytes) };
    }
    return result;
  });
}

/**
 * Captures the live SDL3 Console frame, retrying while the engine reports the SHM frame as
 * still being published ("display frame is still initializing"). That is a normal transient
 * while the guest redraws (for example mid-drag); the app itself retries only once after 50 ms.
 * Bound: only that message is retried, for at most 2 s; every other error fails immediately.
 */
export async function captureSdl3FramePixels(
  vmId: string,
  options: Parameters<typeof captureSdl3FramePixelsOnce>[1] = {},
): Promise<GuestFramePixelSample> {
  const deadline = Date.now() + 2_000;
  for (;;) {
    try {
      return await captureSdl3FramePixelsOnce(vmId, options);
    } catch (error) {
      if (!String(error).includes("still initializing") || Date.now() >= deadline) throw error;
      await new Promise((resolve) => setTimeout(resolve, 100));
    }
  }
}

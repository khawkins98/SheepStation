import { afterEach, describe, expect, it, vi } from "vitest";
import {
  captureSdl3FramePixels,
  inspectRgbaDiversity,
  rgbaColorDominance,
  rgbaRegionRms,
  rgbaSampleDifference,
  rgbaSampleRestoration,
  rgbaSignatureHex,
} from "./console-frame-probe.ts";

function makeRgba(pixels: Array<[number, number, number, number?]>): number[] {
  const out: number[] = [];
  for (const [r, g, b, a = 255] of pixels) {
    out.push(r, g, b, a);
  }
  return out;
}

describe("console-frame-probe pixel analysis", () => {
  it("accepts diverse desktop frames and rejects flat or empty surfaces", () => {
    expect(inspectRgbaDiversity([]).hasPixels).toBe(false);

    const flatBlack = new Array(400).fill(0);
    expect(inspectRgbaDiversity(flatBlack).hasPixels).toBe(false);

    const flatWhite = new Array(400).fill(255);
    expect(inspectRgbaDiversity(flatWhite).hasPixels).toBe(false);

    const desktop = makeRgba([
      [0, 0, 0],
      [255, 255, 255],
      [40, 80, 160],
      [200, 160, 40],
      [80, 180, 60],
      [160, 40, 180],
      [32, 190, 210],
      [220, 60, 40],
    ]);
    const stats = inspectRgbaDiversity(desktop);
    expect(stats.hasPixels).toBe(true);
    expect(stats.distinctColors).toBe(8);
  });

  it("detects blue vs red dominance accurately to catch channel reversal", () => {
    const blueScreen = makeRgba(new Array(20).fill([20, 50, 180]));
    const redSwapped = makeRgba(new Array(20).fill([180, 50, 20]));
    expect(rgbaColorDominance(blueScreen)).toEqual({ blue: 5, red: 0 });
    expect(rgbaColorDominance(redSwapped)).toEqual({ blue: 0, red: 5 });
  });

  it("computes deterministic FNV-1a hex signatures", () => {
    const a = makeRgba([
      [10, 20, 30],
      [40, 50, 60],
    ]);
    const b = makeRgba([
      [10, 20, 31],
      [40, 50, 60],
    ]);
    expect(rgbaSignatureHex([])).toBe("");
    expect(rgbaSignatureHex(a)).toMatch(/^[0-9a-f]{8}$/);
    expect(rgbaSignatureHex(a)).toBe(rgbaSignatureHex(a));
    expect(rgbaSignatureHex(a)).not.toBe(rgbaSignatureHex(b));
  });

  it("measures sample difference and restoration against the 75-unit RGB delta threshold", () => {
    const base = makeRgba([
      [100, 100, 100],
      [100, 100, 100],
      [100, 100, 100],
      [100, 100, 100],
    ]);
    const created = makeRgba([
      [200, 100, 100], // delta 100 (> 75)
      [100, 200, 100], // delta 100 (> 75)
      [110, 110, 110], // delta 30 (<= 75, ignored noise)
      [100, 100, 100],
    ]);
    const cleaned = makeRgba([
      [105, 105, 105], // restored within 15 <= 75
      [180, 180, 100], // still dirty (delta 160)
      [100, 100, 100],
      [100, 100, 100],
    ]);

    expect(rgbaSampleDifference(base, created)).toBe(0.5);
    expect(rgbaSampleDifference(base, [])).toBe(0);
    expect(rgbaSampleRestoration(base, created, cleaned)).toBe(0.5);
    expect(rgbaSampleRestoration([], created, cleaned)).toBe(0);
  });

  it("computes RMS region distance and fails closed with NaN on empty or mismatched lengths", () => {
    expect(Number.isNaN(rgbaRegionRms([], []))).toBe(true);
    expect(Number.isNaN(rgbaRegionRms([0, 0, 0, 255], [0, 0, 0, 255, 0, 0, 0, 255]))).toBe(true);

    const a = makeRgba([[10, 20, 30]]);
    const b = makeRgba([[13, 24, 30]]); // deltas 3, 4, 0 -> (9 + 16 + 0)/3 = 25/3
    expect(rgbaRegionRms(a, a)).toBe(0);
    expect(rgbaRegionRms(a, b)).toBeCloseTo(Math.sqrt(25 / 3), 6);
  });
});

vi.mock("@wdio/globals", () => ({
  browser: {
    executeAsync: (run: Function, ...args: unknown[]) =>
      new Promise(resolve => run(...args, resolve)),
  },
}));

describe("WebDriver Console crop transport", () => {
  afterEach(() => vi.unstubAllGlobals());

  // Exercise the actual WebView callback with a deterministic canvas read.
  function mockCanvas(data: Uint8ClampedArray) {
    vi.stubGlobal("window", { __TAURI_INTERNALS__: {
      invoke: async () => "data:image/png;base64,AAAA",
    } });
    vi.stubGlobal("Image", class {
      naturalWidth = 640;
      naturalHeight = 480;
      onload!: () => void;
      set src(_value: string) { this.onload(); }
    });
    vi.stubGlobal("document", { createElement: () => ({
      getContext: () => ({ drawImage() {}, getImageData: () => ({ data }) }),
      toDataURL: () => "data:image/png;base64,AQID",
    }) });
  }

  it("preserves every channel across chunk boundaries and keeps optional PNG evidence", async () => {
    const data = Uint8ClampedArray.from({ length: 513 * 5 * 4 }, (_, i) => i % 256);
    mockCanvas(data);
    const sample = await captureSdl3FramePixels("test", { cropBox640: [0, 0, 513, 5], includePng: true });
    expect(sample).toEqual({ width: 640, height: 480, cropWidth: 513, cropHeight: 5,
      rgba: Array.from(data), pngBase64: "AQID" });
  });

  it("rejects a truncated crop before computing a signature", async () => {
    mockCanvas(new Uint8ClampedArray(4));
    await expect(captureSdl3FramePixels("test", { cropBox640: [0, 0, 2, 1] }))
      .rejects.toThrow("Incomplete Console crop");
  });
});

import { describe, expect, it } from "vitest";
import fs from "node:fs";
import ts from "typescript";
import { rgbaSignatureHex } from "./console-frame-probe.ts";

// Run the real SDL3 SHM pacing observer extracted from smoke.spec.ts.
const source = fs.readFileSync(new URL("./specs/smoke.spec.ts", import.meta.url), "utf8");
const tree = ts.createSourceFile("smoke.spec.ts", source, ts.ScriptTarget.Latest, true, ts.ScriptKind.TS);
const node = tree.statements.find(n => ts.isFunctionDeclaration(n) && n.name?.text === "runSdl3FrameProbe");
if (!node) throw new Error("missing production SDL3 frame observer");
const code = ts.transpileModule(node.getText(tree), { compilerOptions: { target: ts.ScriptTarget.ES2022 } }).outputText;

async function observe(changingBand: boolean, present = true) {
  let now = 0;
  let tick = 0;
  const sendSdl3Pointer = async () => { now += 1; };
  const sendSdl3Button = async () => { now += 1; };
  const captureSdl3FramePixels = async () => {
    tick += 1;
    if (!present) return { width: 0, height: 0, rgba: [] };
    const rgb = changingBand ? (tick & 0xff) : 99;
    return { width: 800, height: 600, rgba: [rgb, 99, 156, 255] };
  };
  const browser = { pause: async (ms: number) => { now += ms; } };
  const run = new Function(
    "sendSdl3Pointer",
    "sendSdl3Button",
    "captureSdl3FramePixels",
    "rgbaSignatureHex",
    "browser",
    "Date",
    `${code}; return runSdl3FrameProbe;`,
  )(sendSdl3Pointer, sendSdl3Button, captureSdl3FramePixels, rgbaSignatureHex, browser, { now: () => now });
  return run("vm-1", 100, 200, 10, 240, [80, 180, 560, 260], 3);
}

describe("SDL3 Console SHM framebuffer observation", () => {
  it("retains changing SHM band timestamps during the drag workload", async () => {
    const result = await observe(true);
    expect(result.deliveredWaypoints).toBe(3);
    expect(result.samples).toBe(12);
    expect(result.timing).toHaveLength(3);
    expect(result.timing[0]).toEqual({ sent: 2, acknowledged: 3, captures: [0, 0, 0, 0] });
    expect(result.framePresentSamples).toBe(12);
    expect(result.changedAt).toHaveLength(11);
  });

  it("a static framebuffer cannot manufacture a positive timeline", async () => {
    const result = await observe(false);
    expect(result.framePresentSamples).toBe(12);
    expect(result.changedAt).toEqual([]);
  });

  it("an absent SHM frame cannot manufacture changes or a live frame witness", async () => {
    const result = await observe(true, false);
    expect(result.changedAt).toEqual([]);
    expect(result.framePresentSamples).toBe(0);
  });
});

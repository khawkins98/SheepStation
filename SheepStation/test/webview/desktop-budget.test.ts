import { describe, expect, it, vi } from "vitest";
import fs from "node:fs";
import ts from "typescript";

// Execute the production function, not a second implementation of its budget.
const source = fs.readFileSync(new URL("./specs/smoke.spec.ts", import.meta.url), "utf8");
const tree = ts.createSourceFile("smoke.spec.ts", source, ts.ScriptTarget.Latest, true, ts.ScriptKind.TS);
const declaration = tree.statements.find((node) => ts.isFunctionDeclaration(node)
  && node.name?.text === "establishPacingDesktop");
if (!declaration) throw new Error("missing production Desktop function");
const code = ts.transpileModule(declaration.getText(tree), {
  compilerOptions: { target: ts.ScriptTarget.ES2022 },
}).outputText;

type Snap = { windows: object[]; frontWindowIndex?: number };
function fixture(replyMs = 4_000) {
  const clock = { now: 0 };
  const budgets: number[] = [];
  const desktop: Snap = { windows: [] };
  const request = vi.fn(async (_dir, timeout, foreground) => {
    expect(foreground).toBe(true);
    budgets.push(timeout);
    clock.now += replyMs;
    return desktop;
  });
  const qualify = vi.fn(() => true);
  const captureSdl3FramePixels = vi.fn(async () => ({ pngBase64: "AAAA" }));
  const sendSdl3KeyChord = vi.fn(async () => {});
  const browser = { pause: vi.fn(async (ms) => { clock.now += ms; }) };
  const saved = vi.fn();
  const run = new Function(
    "requestGuestUiSnapshot",
    "qualifiedFinderOwnsGuest",
    "captureSdl3FramePixels",
    "sendSdl3KeyChord",
    "MAC_ADB_KEYCODES",
    "browser",
    "fs",
    "path",
    "Date",
    `${code}; return establishPacingDesktop;`,
  )(
    request,
    qualify,
    captureSdl3FramePixels,
    sendSdl3KeyChord,
    { command: 0x37 },
    browser,
    { writeFileSync: saved },
    { join: (...parts: string[]) => parts.join("/") },
    { now: () => clock.now },
  );
  return { run, clock, budgets, request, qualify, browser, saved, desktop, captureSdl3FramePixels, sendSdl3KeyChord };
}

describe("owned Console Desktop observation", () => {
  it("admits three four-second replies inside the original aggregate envelope", async () => {
    const f = fixture();
    await f.run("vm-1", "/owned", "/artifacts");
    expect(f.budgets).toEqual([29_600, 24_900, 20_200]);
    expect(f.clock.now).toBe(13_400);
    expect(f.sendSdl3KeyChord).not.toHaveBeenCalled();
    expect(f.captureSdl3FramePixels).toHaveBeenCalledTimes(1);
    expect(f.saved).toHaveBeenCalledWith("/artifacts/console-pacing-desktop-ui.json", expect.any(String));
  });

  it.each([6, 9])("keeps the input limit separate from confirmations with %i windows", async (count) => {
    const f = fixture(100);
    f.desktop.frontWindowIndex = 0;
    f.desktop.windows = Array.from({ length: count }, (_, index) => ({
      index, title: "Folder", visible: true, contentBounds: { left: 0, top: 20, right: 100, bottom: 100 },
    }));
    f.sendSdl3KeyChord.mockImplementation(async () => {
      f.desktop.windows.pop();
    });
    const run = f.run("vm-1", "/owned", "/artifacts");
    if (count === 6) {
      await run;
      expect(f.request).toHaveBeenCalledTimes(9);
      expect(f.captureSdl3FramePixels).toHaveBeenCalledOnce();
    } else {
      await expect(run).rejects.toThrow("three qualified");
      expect(f.captureSdl3FramePixels).not.toHaveBeenCalled();
    }
    expect(f.sendSdl3KeyChord).toHaveBeenCalledTimes(Math.min(count, 8));
  });

  it("missing nonce authority produces no input or convergence", async () => {
    const f = fixture();
    f.request.mockImplementationOnce(async (_dir, timeout) => {
      f.clock.now += timeout;
      throw new Error("owned nonce missing");
    });
    await expect(f.run("vm-1", "/owned", "/artifacts")).rejects.toThrow("owned nonce missing");
    expect(f.request).toHaveBeenCalledTimes(1);
    expect(f.sendSdl3KeyChord).not.toHaveBeenCalled();
    expect(f.captureSdl3FramePixels).not.toHaveBeenCalled();
    expect(f.saved).toHaveBeenCalledWith("/artifacts/console-pacing-desktop-ui.json", "[]");
  });

  it("a late third positive cannot establish Desktop", async () => {
    const f = fixture(10_000);
    await expect(f.run("vm-1", "/owned", "/artifacts")).rejects.toThrow("three qualified");
    expect(f.request).toHaveBeenCalledTimes(3);
    expect(f.sendSdl3KeyChord).not.toHaveBeenCalled();
    expect(f.captureSdl3FramePixels).not.toHaveBeenCalled();
  });

  it("qualification exhausting the envelope cannot authorize a close", async () => {
    const f = fixture();
    f.desktop.windows = [{ visible: true, title: "Unix", index: 0,
      contentBounds: { left: 10, top: 30, right: 200, bottom: 180 } }];
    f.desktop.frontWindowIndex = 0;
    f.qualify.mockImplementationOnce(() => { f.clock.now = 29_600; return true; });
    await expect(f.run("vm-1", "/owned", "/artifacts")).rejects.toThrow("three qualified");
    expect(f.sendSdl3KeyChord).not.toHaveBeenCalled();
  });

  it("foreign ownership refuses before close or input", async () => {
    const f = fixture();
    f.qualify.mockReturnValueOnce(false);
    await expect(f.run("vm-1", "/owned", "/artifacts")).rejects.toThrow("qualified foreground Finder");
    expect(f.sendSdl3KeyChord).not.toHaveBeenCalled();
  });
});

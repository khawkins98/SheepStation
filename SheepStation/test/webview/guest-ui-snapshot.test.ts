import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { finderContext, guardedFinderOpen, waitForGuestUiSnapshot } from "./guest-ui-snapshot";

describe("guest UI snapshot publication", () => {
  let dir: string;
  const pause = (ms: number) => new Promise<void>((resolve) => setTimeout(resolve, ms));
  const write = (name: string, nonce: string) =>
    fs.writeFileSync(path.join(dir, name), JSON.stringify({ nonce }));

  beforeEach(() => {
    dir = fs.mkdtempSync(path.join(os.tmpdir(), "ss-ui-snapshot-"));
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
    fs.rmSync(dir, { recursive: true, force: true });
  });

  it("accepts a nonce-matched snapshot arriving after ten seconds within the thirty-second bound", async () => {
    write("ns_ui.done", "requested");
    write("ns_ui.A.json", "stale");
    let settled = false;
    const result = waitForGuestUiSnapshot(dir, "requested", 30_000, pause);
    void result.then(() => { settled = true; });
    await vi.advanceTimersByTimeAsync(10_100);
    expect(settled).toBe(false); // A matching completion alone cannot admit stale data.
    write("ns_ui.A.json", "requested");
    await vi.advanceTimersByTimeAsync(50);
    await expect(result).resolves.toEqual({ nonce: "requested" });
  });

  it("requires the completion nonce too and stops at the declared ceiling", async () => {
    write("ns_ui.done", "stale");
    write("ns_ui.A.json", "requested");
    const result = waitForGuestUiSnapshot(dir, "requested", 30_000, pause);
    const failure = expect(result).rejects.toThrow("within 30000 ms");
    await vi.advanceTimersByTimeAsync(30_000);
    await failure;
  });
});

describe("Finder Open input context", () => {
  const window = { index: 0, visible: true, active: true, title: "Desktop", ptr: "0x1234" };
  const sample = { nonce: "a", ticks: 10, frontWindowIndex: 0, windows: [window] };
  const previous = finderContext(sample, true, "Desktop");
  const fresh = { ...sample, nonce: "b" };
  it("accepts a new matching observation", () => {
    expect(finderContext(fresh, true, "Desktop", previous).ptr).toBe(window.ptr);
  });
  it("refuses stale, conflicting and unqualified observations", () => {
    for (const bad of [sample, { ...fresh, ticks: 1 }, { ...fresh, windows: [{ ...window, ptr: "0x5678" }] },
      { ...fresh, windows: [{ ...window, isDialog: true }] }]) {
      expect(() => finderContext(bad, true, "Desktop", previous)).toThrow(/refused/);
    }
    expect(() => finderContext(fresh, false, "Desktop", previous)).toThrow(/refused/);
  });
});

// Use the real, stdlib-only UIDump validator. Unit-only worktrees need
// not have the live packaged runner's dedicated E2E virtual environment.
const validations = vi.hoisted(() => [] as { nonce: string; name: string }[]);
vi.mock("node:child_process", async importOriginal => {
  const { spawnSync } = await importOriginal<typeof import("node:child_process")>();
  return {
    spawnSync(_python: string, args: string[], options: { input: string; encoding: "utf8" }) {
      const sample = JSON.parse(options.input);
      validations.push({ nonce: sample.nonce, name: sample.uiOwnership.process.name });
      return spawnSync("python3", args, options);
    },
  };
});

for (const [target, parent] of [
  ["Exchange", "Desktop"], ["optical", "Desktop"], ["UnClassic", "Desktop"],
  ["Software Center", "UnClassic"], ["Firefox", "UnClassic"],
] as const) {
  describe(`packaged Finder dispatch for ${target}`, () => {
    const observe = (nonce: string, name = "Finder", ptr = "0x1234") => {
      const control = { psn: [0, 100], err: 0 };
      const nameHex = Buffer.from(name).toString("hex");
      return {
        nonce, ticks: 20, frontWindowIndex: 0, modalActive: false, frontWindowIsDialogRecord: false,
        menuBar: { menus: [{ title: "File" }, { title: "Special" }] },
        windows: [{ index: 0, title: parent, visible: true, active: true, ptr }],
        dserrCode: { status: "readable", valueHex: "0000", source: "ReadMacInt16",
          view: "guest-low-memory", address: "0x00000af0" },
        uiOwnership: {
          schemaVersion: 1, source: "ProcessManager", nonce, status: "QUALIFIED", reason: "stable-foreground",
          ticksBegin: 19, ticksEnd: 21, infoErr: 0, currentBefore: control, frontBefore: control,
          frontAfter: control, currentAfter: control,
          process: {
            psn: control.psn, name, nameHex, launchDate: 10,
            typeHex: name === "Finder" ? "464e4452" : "4150504c",
            signatureHex: name === "Finder" ? "4d414353" : "74747874",
            appSpec: { vRefNum: -1, parID: 30, name, nameHex },
          },
          guestBuffer: {
            mode: "guest-owned-full", ptrHex: "00060000", size: 240,
            allocationReturned: true, allocationErr: 0, spanValid: true, queryCalls: 5, exportChunks: 50,
            guardsValid: true, disposalAttempted: true, disposalReturned: true, disposalErr: 0,
            dserrBefore: 0, dserrAfter: 0,
          },
        },
      };
    };

    beforeEach(() => { validations.length = 0; });

    it("replays refusals without input and sends the normal actions in order", async () => {
      const events: string[] = [];
      const after = observe("after");
      const samples = [observe("before"), after];
      const result = await guardedFinderOpen(target, async () => {
        events.push("read");
        return samples.shift()!;
      }, async () => events.push("type"), async () => events.push("open"));
      expect(events).toEqual(["read", "type", "read", "open"]);
      expect(validations).toEqual([
        { nonce: "before", name: "Finder" },
        { nonce: "after", name: "Finder" },
        { nonce: "after", name: "SimpleText" },
      ]);
      expect(after).toEqual(observe("after"));
      expect(result).toEqual({ parent, target, controls: [
        { before: "open", reason: "unqualified-owner", inputs: 0 },
        { before: "open", reason: "stale-nonce", inputs: 0 },
        { before: "open", reason: "replaced-parent", inputs: 0 },
      ] });
    });

    it("withholds both selection and Open if the owner is unqualified", async () => {
      const type = vi.fn(), open = vi.fn();
      await expect(guardedFinderOpen(target, async () => observe("before", "SimpleText"), type, open))
        .rejects.toThrow("unqualified-owner");
      expect(type).not.toHaveBeenCalled();
      expect(open).not.toHaveBeenCalled();
    });

    it("does not count a malformed foreground receipt as an owner refusal", async () => {
      const type = vi.fn(), open = vi.fn();
      const after = observe("after");
      after.uiOwnership.process.appSpec.nameHex = "00";
      const samples = [observe("before"), after];
      await expect(guardedFinderOpen(target, async () => samples.shift()!, type, open))
        .rejects.toThrow("Foreground UI qualification refused");
      expect(type).toHaveBeenCalledTimes(1);
      expect(open).not.toHaveBeenCalled();
      expect(validations).toHaveLength(2);
    });

    it.each([
      ["stale-nonce", observe("before")],
      ["replaced-parent", observe("after", "Finder", "0x5678")],
      ["unqualified-owner", observe("after", "SimpleText")],
    ] as const)("withholds Open after selection on %s", async (reason, after) => {
      const type = vi.fn(), open = vi.fn();
      const samples = [observe("before"), after];
      await expect(guardedFinderOpen(target, async () => samples.shift()!, type, open))
        .rejects.toThrow(reason);
      expect(type).toHaveBeenCalledTimes(1);
      expect(open).not.toHaveBeenCalled();
      expect(validations).toHaveLength(2);
    });
  });
}

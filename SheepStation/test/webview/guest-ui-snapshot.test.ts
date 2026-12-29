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

for (const [target, parent] of [
  ["Exchange", "Desktop"], ["optical", "Desktop"],
  ["Software Center", "UnClassic"], ["Firefox", "UnClassic"],
] as const) {
  describe(`packaged Finder dispatch for ${target}`, () => {
    const observe = (nonce: string, qualified = true, ptr = "0x1234") => ({
      snapshot: { nonce, ticks: 20, frontWindowIndex: 0,
        windows: [{ index: 0, title: parent, visible: true, active: true, ptr }] },
      qualified,
    });

    it("replays refusals without input and sends the normal actions in order", async () => {
      const events: string[] = [];
      const samples = [observe("before"), observe("after")];
      const result = await guardedFinderOpen(target, async () => {
        events.push("read");
        return samples.shift()!;
      }, async () => events.push("type"), async () => events.push("open"));
      expect(events).toEqual(["read", "type", "read", "open"]);
      expect(result).toEqual({ parent, target, controls: [
        { before: "selection", reason: "unqualified-owner", inputs: 0 },
        { before: "open", reason: "stale-nonce", inputs: 0 },
        { before: "open", reason: "replaced-parent", inputs: 0 },
      ] });
    });

    it("withholds both selection and Open if the owner is unqualified", async () => {
      const type = vi.fn(), open = vi.fn();
      await expect(guardedFinderOpen(target, async () => observe("before", false), type, open))
        .rejects.toThrow("unqualified-owner");
      expect(type).not.toHaveBeenCalled();
      expect(open).not.toHaveBeenCalled();
    });

    it.each([
      ["stale-nonce", observe("before")],
      ["replaced-parent", observe("after", true, "0x5678")],
      ["unqualified-owner", observe("after", false)],
    ] as const)("withholds Open after selection on %s", async (reason, after) => {
      const type = vi.fn(), open = vi.fn();
      const samples = [observe("before"), after];
      await expect(guardedFinderOpen(target, async () => samples.shift()!, type, open))
        .rejects.toThrow(reason);
      expect(type).toHaveBeenCalledTimes(1);
      expect(open).not.toHaveBeenCalled();
    });
  });
}

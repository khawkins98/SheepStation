import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { waitForGuestUiSnapshot } from "./guest-ui-snapshot";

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

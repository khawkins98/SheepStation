import { describe, expect, it } from "vitest";
import { skipWhileRunning } from "./skip-while-running.ts";

describe("skipWhileRunning", () => {
  it("skips a tick that arrives while the previous one is still in flight", async () => {
    let started = 0;
    let release!: () => void;
    const tick = skipWhileRunning(async () => {
      started += 1;
      await new Promise<void>((resolve) => { release = resolve; });
    });
    const first = tick();
    await tick();
    expect(started).toBe(1);
    release();
    await first;
    const third = tick();
    expect(started).toBe(2);
    release();
    await third;
  });

  it("reports a failure and keeps ticking afterwards", async () => {
    const errors: unknown[] = [];
    let calls = 0;
    const tick = skipWhileRunning(async () => {
      calls += 1;
      if (calls === 1) throw new Error("backend away");
    }, (err) => errors.push(err));
    await tick();
    await tick();
    expect(calls).toBe(2);
    expect(errors).toHaveLength(1);
  });
});

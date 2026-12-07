import { describe, expect, it } from "vitest";
import { GuestVmStatusCache } from "./guest-vm-status-cache.ts";

describe("GuestVmStatusCache", () => {
  it("discards a delayed old-run reply after a same-timestamp restart", () => {
    const cache = new GuestVmStatusCache();
    // launchedAtMs is deliberately absent here: two launches may share it, but their supervisor
    // generation is distinct, so a stale receipt must still be refused.
    cache.expectRun("mac", 10);
    const oldRequest = cache.requestEpoch("mac");
    cache.clear("mac");
    cache.expectRun("mac", 20);
    const currentRequest = cache.requestEpoch("mac");
    expect(cache.apply("mac", currentRequest, { runId: 20, requested: true, observed: false })).toBe(true);
    expect(cache.apply("mac", oldRequest, { runId: 10, requested: true, observed: true })).toBe(false);
    expect(cache.value("mac")?.runId).toBe(20);
    expect(cache.value("mac")?.observed).toBe(false);
  });

  it("does not let an older unobserved reply erase publication", () => {
    const cache = new GuestVmStatusCache();
    cache.expectRun("mac", 20);
    const request = cache.requestEpoch("mac");
    cache.apply("mac", request, { runId: 20, requested: true, observed: true });
    expect(cache.apply("mac", request, { runId: 20, requested: true, observed: false })).toBe(false);
    expect(cache.value("mac")?.observed).toBe(true);
  });

  it("fences the old receipt while a requested restart still reports its old run", () => {
    const cache = new GuestVmStatusCache();
    cache.expectRun("mac", 10);
    const oldRequest = cache.requestEpoch("mac");
    cache.apply("mac", oldRequest, { runId: 10, requested: true, observed: true });

    // Production ordering: request_guest_restart succeeds, but the old wrapper remains visible
    // to both supervisor and status polls until it exits and the replacement is spawned.
    cache.restartPending("mac", 10);
    cache.expectRun("mac", 10);
    const fencedRequest = cache.requestEpoch("mac");
    expect(cache.apply("mac", fencedRequest, { runId: 10, requested: true, observed: true })).toBe(false);
    expect(cache.value("mac")).toBeUndefined();

    cache.expectRun("mac", 20);
    const replacementRequest = cache.requestEpoch("mac");
    expect(cache.apply("mac", replacementRequest, { runId: 20, requested: true, observed: false })).toBe(true);
    expect(cache.value("mac")?.runId).toBe(20);
  });

  it("uses the restart command generation when launch-time polling was unavailable", () => {
    const cache = new GuestVmStatusCache();
    // A prior status poll can have populated this receipt even if launch-time polling failed, so
    // there is no expected run for restartPending to infer from.
    const oldRequest = cache.requestEpoch("mac");
    cache.apply("mac", oldRequest, { runId: 10, requested: true, observed: true });

    // The restart command reads the authoritative running entry and supplies its generation.
    cache.restartPending("mac", 10);
    const fencedRequest = cache.requestEpoch("mac");
    expect(cache.apply("mac", fencedRequest, { runId: 10, requested: true, observed: true })).toBe(false);
    expect(cache.value("mac")).toBeUndefined();
  });

  it("clears the restart fence when a same-PID restart advances the supervisor runId", () => {
    const cache = new GuestVmStatusCache();
    cache.expectRun("mac", 10);
    const oldRequest = cache.requestEpoch("mac");
    cache.apply("mac", oldRequest, { runId: 10, requested: true, observed: true });

    // Console restart requested for generation 10
    cache.restartPending("mac", 10);
    const fencedRequest = cache.requestEpoch("mac");
    expect(cache.apply("mac", fencedRequest, { runId: 10, requested: true, observed: true })).toBe(false);
    expect(cache.value("mac")).toBeUndefined();

    // Same-PID restart observed: supervisor advances runId from 10 to 11
    cache.expectRun("mac", 11);
    const newRequest = cache.requestEpoch("mac");
    expect(cache.apply("mac", newRequest, { runId: 11, requested: true, observed: false })).toBe(true);
    expect(cache.value("mac")?.runId).toBe(11);
    expect(cache.value("mac")?.observed).toBe(false);
  });
});

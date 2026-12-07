import { describe, expect, it, vi } from "vitest";
import { requestSoftwareCancellation } from "./software-cancellation";

describe("software cancellation UI outcomes", () => {
  it("does not turn a false response into a terminal Cancelling state", async () => {
    const cancel = vi.fn(async () => false);
    const outcome = await requestSoftwareCancellation(cancel);

    expect(outcome.kind).toBe("rejected");
    expect(outcome.kind === "rejected" && outcome.detail).toContain("try Cancel again");
    expect(cancel).toHaveBeenCalledOnce();
  });

  it("turns a command error into an actionable retry state", async () => {
    const outcome = await requestSoftwareCancellation(async () => {
      throw new Error("backend unavailable");
    });

    expect(outcome.kind).toBe("rejected");
    expect(outcome.kind === "rejected" && outcome.detail).toContain("backend unavailable");
    expect(outcome.kind === "rejected" && outcome.detail).toContain("try Cancel again");
  });
});

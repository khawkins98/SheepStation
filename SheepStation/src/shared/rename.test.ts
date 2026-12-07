import { describe, expect, it } from "vitest";
import { renameOutcome } from "./rename.ts";

describe("rename outcome", () => {
  it("renames to a genuinely new name", () => {
    expect(renameOutcome("Old", "New")).toEqual({ action: "rename", name: "New" });
  });

  it("refuses an empty name rather than leaving a Mac unnamed", () => {
    // The Library's whole job is telling Macs apart. A blank name defeats it.
    expect(renameOutcome("Old", "")).toEqual({ action: "keep", reason: "empty" });
    expect(renameOutcome("Old", "   ")).toEqual({ action: "keep", reason: "empty" });
  });

  it("does no work when the name has not changed", () => {
    expect(renameOutcome("Old", "Old")).toEqual({ action: "keep", reason: "unchanged" });
    // Trimming must not turn a no-op into a write.
    expect(renameOutcome("Old", "  Old  ")).toEqual({ action: "keep", reason: "unchanged" });
  });

  it("trims a name it does accept", () => {
    expect(renameOutcome("Old", "  New  ")).toEqual({ action: "rename", name: "New" });
  });
});

import { describe, expect, it } from "vitest";
import { measuredPercent, progressDetail, type StageProgress } from "./stage-progress";

const progress = (completed: number | null, total: number | null): StageProgress =>
  ({ version: 1, phase: "fetch", completed, total });

describe("software staging progress", () => {
  it("reports a percentage only from a valid producer total", () => {
    expect(measuredPercent(progress(25, 100))).toBe(25);
    expect(measuredPercent(progress(25, null))).toBeNull();
    expect(measuredPercent(progress(101, 100))).toBeNull();
    expect(measuredPercent(progress(0, 0))).toBeNull();
  });

  it("names an unknown total as indeterminate", () => {
    expect(progressDetail(progress(25, null))).toContain("did not provide a total size");
    expect(progressDetail(progress(25, 100))).toContain("25%");
  });

  it("prefixes per-item progress when multi-package metadata is present", () => {
    expect(progressDetail({
      version: 1,
      phase: "fetch",
      completed: 50,
      total: 100,
      item: "Audion 3.0.2",
      itemIndex: 1,
      itemTotal: 4,
    })).toBe("Audion 3.0.2 (1 of 4): Downloaded 50% (50 of 100 bytes).");

    expect(progressDetail({
      version: 1,
      phase: "prepare",
      completed: null,
      total: null,
      item: "MacZip 1.06",
      itemIndex: 2,
      itemTotal: 4,
    })).toBe("MacZip 1.06 (2 of 4): Unpacking package…");

    expect(progressDetail({
      version: 1,
      phase: "prepare",
      completed: null,
      total: null,
    })).toBe("Unpacking and building a disc Mac OS can read.");

    // Malformed item bounds fail closed without claiming impossible counts.
    expect(progressDetail({
      version: 1,
      phase: "verify",
      completed: null,
      total: null,
      item: "Audion 3.0.2",
      itemIndex: 5,
      itemTotal: 4,
    })).toBe("Audion 3.0.2: Checking the completed download.");
  });
});

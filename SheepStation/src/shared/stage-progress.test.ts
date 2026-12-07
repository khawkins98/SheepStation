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
});

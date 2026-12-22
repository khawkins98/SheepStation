import { describe, expect, it } from "vitest";
import fs from "node:fs";
import { isRunningVmState } from "./vm-row-state.ts";

describe("Library row running-state matcher (#3684)", () => {
  it.each(["Running", "Running · 3s", "Running · 1m 02s", "Running · 1:02:03"])(
    "accepts %s", text => expect(isRunningVmState(text)).toBe(true));

  it.each(["Stopped", "Running ·", "Running · ", "Starting", " Running", "Not Running"])(
    "refuses %j", text => expect(isRunningVmState(text)).toBe(false));

  it("matches the separator the product row actually renders", () => {
    // Guard against the product changing its separator while this matcher keeps the old one.
    const libraryView = fs.readFileSync(new URL("../../src/library/library-view.ts", import.meta.url), "utf8");
    expect(libraryView).toContain('`Running${elapsed ? " · " + elapsed : ""}`');
  });
});

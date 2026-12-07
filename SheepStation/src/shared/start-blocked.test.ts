import { describe, expect, it } from "vitest";
import { startBlockedAttributes } from "./start-blocked.ts";

describe("startBlockedAttributes (#2573)", () => {
  it("adds nothing when starting a Mac is available", () => {
    expect(startBlockedAttributes(null, "launch-recovery")).toBe("");
    expect(startBlockedAttributes(null, null)).toBe("");
  });

  it("disables the control and says why in its title", () => {
    const attrs = startBlockedAttributes('No "engine" found', null);
    expect(attrs).toContain(" disabled");
    expect(attrs).toContain('title="No &quot;engine&quot; found"');
  });

  it("points at the recovery banner only when that banner is on the page", () => {
    expect(startBlockedAttributes("why", "launch-recovery")).toContain('aria-describedby="launch-recovery"');
    // The Console never renders the banner; a dangling reference there drops the description.
    expect(startBlockedAttributes("why", null)).not.toContain("aria-describedby");
  });
});

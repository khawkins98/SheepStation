import { describe, expect, it } from "vitest";
import { renderGuestVmStateNotice } from "./sections.ts";

// #1897: the default VM stub ($B78 = 0) is not "VM off"; Mac OS treats it as failed VM and
// disables extensions. The UI must warn on that receipt and never describe it as plain "off".
describe("renderGuestVmStateNotice", () => {
  it("warns loudly for the forced-zero default without leaking internal issue numbers", () => {
    const html = renderGuestVmStateNotice("forced-zero");
    expect(html).toContain("Warning");
    expect(html).toContain("not switched off");
    expect(html).toContain("extensions disabled");
    expect(html).not.toContain("#1897");
  });

  it("describes the faithful switched-off state without a warning", () => {
    const html = renderGuestVmStateNotice("switched-off");
    expect(html).toContain("switched off");
    expect(html).not.toContain("Warning");
  });

  it("explains hybrid as Off or the out-of-scope default, without a warning", () => {
    const html = renderGuestVmStateNotice("hybrid");
    expect(html).toContain("stays off for this run");
    expect(html).toContain("declines");
    expect(html).toContain("64 MB");
    expect(html).toContain("1024 MB");
    expect(html).not.toContain("#1897");
    expect(html).not.toContain("#3451");
    expect(html).not.toContain("Warning");
    // #3451: hybrid is no longer described as the default everywhere, nor VM-on as experimental.
    expect(html).not.toMatch(/experimental/i);
  });

  it("says Mac OS starts Virtual Memory itself when guest-controlled", () => {
    const html = renderGuestVmStateNotice("guest-controlled");
    expect(html).toContain("own Virtual Memory setting decides");
    expect(html).toContain("Memory control panel");
    expect(html).not.toMatch(/experimental/i);
  });

  it("renders nothing when no receipt has been seen", () => {
    expect(renderGuestVmStateNotice(null)).toBe("");
    expect(renderGuestVmStateNotice(undefined)).toBe("");
    expect(renderGuestVmStateNotice("something-new")).toBe("");
  });
});

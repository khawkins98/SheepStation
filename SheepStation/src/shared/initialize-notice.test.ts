import { beforeAll, describe, expect, it, vi } from "vitest";
import {
  DRIVE_SETUP_STEPS,
  freshDiskReviewStatus,
  INITIALIZE_NOTICE_WHY,
  INITIALIZE_REVIEW_LINE,
  initializeNoticeKey,
  renderInitializeNotice,
  shouldShowInitializeNotice,
} from "./initialize-notice.ts";

beforeAll(() => {
  // The shared escaper delegates to a text node; same stub as install-callouts.test.ts.
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;");
        },
      };
    },
  });
});

const base = { phase: "installer", imported: false, running: true, dismissed: false };

describe("initialize notice (#2640)", () => {
  it("shows for a running fresh install that has not dismissed it", () => {
    expect(shouldShowInitializeNotice(base)).toBe(true);
  });
  it.each(["installed", "pending", "failed", "source", null, undefined])("hides in phase %s", (phase) => {
    expect(shouldShowInitializeNotice({ ...base, phase })).toBe(false);
  });
  it("hides for imported disks, stopped Macs and after dismissal", () => {
    expect(shouldShowInitializeNotice({ ...base, imported: true })).toBe(false);
    expect(shouldShowInitializeNotice({ ...base, running: false })).toBe(false);
    expect(shouldShowInitializeNotice({ ...base, dismissed: true })).toBe(false);
  });
  it("hides when the disk was pre-formatted, and keeps it for the blank fallback (#2640)", () => {
    expect(shouldShowInitializeNotice({ ...base, diskFormat: "preformatted" })).toBe(false);
    expect(shouldShowInitializeNotice({ ...base, diskFormat: "blank" })).toBe(true);
    expect(shouldShowInitializeNotice({ ...base, diskFormat: null })).toBe(true);
  });
  it("says ready to install only when the installer check passed", () => {
    expect(freshDiskReviewStatus(true)).toBe("(ready to install)");
    expect(freshDiskReviewStatus(false)).toBe("(unformatted)");
    expect(freshDiskReviewStatus(null)).toBe("(unformatted)");
  });
  it("keys dismissal per Mac and renders an escaped dismiss action", () => {
    expect(initializeNoticeKey("a")).not.toBe(initializeNoticeKey("b"));
    const html = renderInitializeNotice('x"y');
    expect(html).toContain("click Initialize");
    expect(html).toContain('data-id="x&quot;y"');
  });
  it("names the Drive Setup path, not a boot-time prompt Mac OS never shows (#2647)", () => {
    // A fully blank disk gets no "This disk is unreadable ... Initialize?" dialog; the
    // maintainer-confirmed path is Drive Setup on the CD. Pin the exact sentence so the copy
    // cannot drift back to promising the prompt.
    expect(DRIVE_SETUP_STEPS).toBe(
      "Open the Mac OS 9.2.2 CD → Utilities → Drive Setup, select the <not initialized> drive and click Initialize.");
    expect(INITIALIZE_REVIEW_LINE).toContain(DRIVE_SETUP_STEPS);
    expect(INITIALIZE_REVIEW_LINE).not.toMatch(/will ask/i);
    expect(INITIALIZE_NOTICE_WHY).not.toMatch(/will ask/i);
    const html = renderInitializeNotice("m");
    expect(html).toContain("Utilities → Drive Setup");
    expect(html).toContain("&lt;not initialized&gt;");
  });
});

import { describe, expect, it } from "vitest";
import { renderDropZone } from "./drop-zone.ts";

/** The accessible name a button with no aria-label gets: its text, minus aria-hidden parts. */
function nameFromContent(html: string): string {
  return html
    .replace(/<[^>]*aria-hidden="true"[^>]*>[^<]*<\/[^>]+>/g, "")
    .replace(/<[^>]*>/g, " ")
    .replace(/\s+/g, " ")
    .trim();
}

describe("wizard drop zones (#2573)", () => {
  it("hides the decorative emoji, so the name starts with what the button does", () => {
    const html = renderDropZone({ action: "pick-disk", icon: "💿", inner: '<div class="drop-text">Choose a Mac OS 9.2.2 installer ISO</div>' });
    expect(html).toContain('<div class="drop-icon" aria-hidden="true">💿</div>');
    expect(nameFromContent(html)).toBe("Choose a Mac OS 9.2.2 installer ISO Choose File…");
  });

  it("shows a Choose File… pill and drag hint without nesting a button", () => {
    const html = renderDropZone({ action: "pick-disk", icon: "💿", inner: '<div class="drop-text">Choose a Mac OS 9.2.2 installer ISO</div>' });
    expect(html).toContain('<span class="drop-choose">Choose File…</span><span class="drop-or" aria-hidden="true">or drag it here</span>');
    expect(html.match(/<button/g)).toHaveLength(1);
    // Label in name (WCAG 2.5.3): the visible pill text is part of the name; the drag hint is not.
    expect(nameFromContent(html)).toBe("Choose a Mac OS 9.2.2 installer ISO Choose File…");
    expect(renderDropZone({ action: "pick-disk", chooseLabel: "Choose Another…", inner: "x" })).toContain(">Choose Another…<");
    expect(renderDropZone({ action: "pick-cd", small: true, inner: "x" })).not.toContain("drop-affordance");
  });

  it("is a plain button, without a role or tabindex restating what a button already is", () => {
    const html = renderDropZone({ action: "pick-cd", small: true, inner: "x" });
    expect(html).toMatch(/^<button class="drop-zone small" data-action="pick-cd">/);
    expect(html).not.toContain("role=");
    expect(html).not.toContain("tabindex");
    expect(html).not.toContain("drop-icon");
  });
});

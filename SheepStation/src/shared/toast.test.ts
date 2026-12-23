import { describe, expect, it } from "vitest";
import stylesCss from "../styles.css?raw";

/** The declarations of one top-level rule, by exact selector. */
function rule(selector: string): string {
  const escaped = selector.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const match = stylesCss.match(new RegExp(`(?:^|\\n)${escaped} \\{([^}]*)\\}`));
  if (!match) throw new Error(`no rule for ${selector}`);
  return match[1];
}

/**
 * Dogfood 2026-10-27 (#2660): the success toast was translucent green on a green tint, sitting
 * over the Console's media buttons. Pin the properties that made it unreadable, not the look.
 */
describe("toast styling", () => {
  it("is an opaque panel in the app's surface colours", () => {
    const toast = rule(".toast");
    expect(toast).toMatch(/background: var\(--ss-surface\);/);
    expect(toast).toMatch(/color: var\(--ss-text\);/);
  });

  it("marks its kind with an accent, not a fill or coloured text", () => {
    for (const variant of [".toast-info", ".toast-success"]) {
      const body = rule(variant);
      expect(body).not.toMatch(/background|(^|[^-])color:/);
      expect(body).toMatch(/--toast-accent:/);
    }
  });

  it("never takes a click meant for what is under it", () => {
    expect(rule("#toast-container")).toMatch(/pointer-events: none;/);
    expect(rule(".toast")).toMatch(/pointer-events: none;/);
  });

  it("does not animate under reduced motion", () => {
    expect(stylesCss).toMatch(/@media \(prefers-reduced-motion: reduce\) \{\s*\.toast \{ animation: none; \}/);
  });

  it("anchors bottom-left so it never covers the bottom-right library actions", () => {
    const container = rule("#toast-container");
    expect(container).toMatch(/left: 20px;/);
    expect(container).not.toMatch(/right: 20px;/);
    expect(container).toMatch(/align-items: flex-start;/);
  });

  it("enables pointer events only on opt-in interactive toasts", () => {
    expect(rule(".toast--interactive")).toMatch(/pointer-events: auto;/);
  });
});
